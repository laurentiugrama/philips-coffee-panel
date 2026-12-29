/* Web settings (design 7.5): one HTTP server on port 80 for the settings pages, the firmware upload (ota.c) and the
   diagnostics (diag.c). In setup mode the same server serves the setup portal instead (portal.c). */
#include "web.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "backend.h"
#include "cJSON.h"
#include "diag.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "hub.h"
#include "net.h"
#include "ota.h"
#include "portal.h"
#include "roles.h"
#include "settings.h"
#include "web_api.h"
#include "web_assets.h"
#include "bsp_display.h"
#include "panel_conf.h"
#define MIN_FREE (24 * 1024) /* design 10: internal RAM left with the link and the server both up */
#define BODY_MAX 4096
static const char *TAG = "web";
static httpd_handle_t s_srv;
static bool s_portal, s_on_demand;
static SemaphoreHandle_t s_lock;
static esp_timer_handle_t s_close;
static char s_url[48];

static void lock(void)
{
    if (!s_lock) {
        s_lock = xSemaphoreCreateMutex();
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
}
static void unlock(void) { xSemaphoreGive(s_lock); }

static esp_err_t send_page(httpd_req_t *req, const char *path)
{
    for (const web_asset_t *a = WEB_ASSETS; a->path; a++) {
        if (!strcmp(a->path, path)) {
            httpd_resp_set_type(req, "text/html; charset=utf-8");
            httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
            httpd_resp_set_hdr(req, "Cache-Control", "no-store");
            return httpd_resp_send(req, (const char *)a->gz, a->len);
        }
    }
    httpd_resp_send_404(req);
    return ESP_FAIL;
}

static esp_err_t send_json(httpd_req_t *req, const char *json)
{
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, json);
}

static esp_err_t send_result(httpd_req_t *req, bool ok, const char *err, bool restart)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", ok);
    if (!ok) {
        cJSON_AddStringToObject(o, "error", err);
    }
    cJSON_AddBoolToObject(o, "restart", restart);
    char *t = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    if (!ok) {
        httpd_resp_set_status(req, "400 Bad Request");
    }
    esp_err_t e = send_json(req, t ? t : "{}");
    cJSON_free(t);
    return e;
}

/* ---- auth: every protected request, GET or POST, goes through web_auth ----
   Lock-out: 5 wrong passwords within 60 s and every request gets 429 for 30 s, without a check and without a wait
   in the server task. A state-changing request (POST) also needs X-Coffee-Panel: 1 and a same-host Origin/Referer. */
static lockout_t s_lockout;
static web_auth_t s_last = WA_OK;

static const char *hdr(httpd_req_t *req, const char *name, char *buf, size_t n)
{
    return httpd_req_get_hdr_value_str(req, name, buf, n) == ESP_OK ? buf : NULL;
}

bool web_csrf_req(httpd_req_t *req)
{
    char x[4], origin[80], referer[120], host[64];
    const char *xh = hdr(req, "X-Coffee-Panel", x, sizeof x);
    const char *o = hdr(req, "Origin", origin, sizeof origin);
    const char *r = hdr(req, "Referer", referer, sizeof referer);
    const char *h = hdr(req, "Host", host, sizeof host);
    /* a header too long for its buffer comes back as absent: treat that as a foreign origin */
    if (!o && httpd_req_get_hdr_value_len(req, "Origin")) {
        o = "http://invalid";
    }
    if (!r && httpd_req_get_hdr_value_len(req, "Referer")) {
        r = "http://invalid/";
    }
    return web_csrf_ok(xh, o, r, h);
}

web_auth_t web_auth(httpd_req_t *req)
{
    int64_t now = esp_timer_get_time() / 1000;
    if (lockout_blocked(&s_lockout, now)) {
        return s_last = WA_LOCKED;
    }
    if (req->method == HTTP_POST && !web_csrf_req(req)) {
        return s_last = WA_CSRF;
    }
    char v[160];
    bool ok = false;
    if (httpd_req_get_hdr_value_str(req, "Authorization", v, sizeof v) == ESP_OK) {
        ok = web_basic_ok(v, S.web_pass);
    } else if (PANEL_OTA_PASSWORD[0] && httpd_req_get_hdr_value_str(req, "X-Panel-Key", v, sizeof v) == ESP_OK) {
        ok = web_ct_equal(v, PANEL_OTA_PASSWORD, sizeof v); /* tools/ota_upload.py */
    } else {
        /* no credentials: the browser's first request before it asks for the password; not a failure */
        return s_last = S.web_pass[0] ? WA_DENIED : WA_NO_PASSWORD;
    }
    memset(v, 0, sizeof v);
    if (!ok) {
        lockout_fail(&s_lockout, now);
        ESP_LOGW(TAG, "wrong password from the network%s", lockout_blocked(&s_lockout, now) ? ": locked for 30 s" : "");
        return s_last = WA_DENIED;
    }
    return s_last = WA_OK;
}

esp_err_t web_deny(httpd_req_t *req)
{
    switch (s_last) {
    case WA_LOCKED:
        httpd_resp_set_status(req, "429 Too Many Requests");
        httpd_resp_set_hdr(req, "Retry-After", "30");
        return httpd_resp_sendstr(req, "Too many wrong passwords: try again in 30 s.\n");
    case WA_CSRF:
        httpd_resp_set_status(req, "403 Forbidden");
        return httpd_resp_sendstr(req, "Refused: not sent by the settings page (X-Coffee-Panel header, same origin).\n");
    case WA_NO_PASSWORD:
        httpd_resp_set_status(req, "403 Forbidden");
        return httpd_resp_sendstr(req, "No web settings password is set: set one in the setup portal (factory reset).\n");
    default:
        httpd_resp_set_status(req, "401 Unauthorized");
        httpd_resp_set_hdr(req, "WWW-Authenticate", "Basic realm=\"Coffee panel\", charset=\"UTF-8\"");
        return httpd_resp_sendstr(req, "Password needed.\n");
    }
}
#define AUTH(req)                          \
    do {                                   \
        if (web_auth(req) != WA_OK) {      \
            return web_deny(req);          \
        }                                  \
    } while (0)

/* the request body, NUL-terminated, malloc'd; NULL when too long, stalled or broken. *len: bytes to wipe. */
static char *read_body(httpd_req_t *req, size_t *len)
{
    *len = 0;
    if (req->content_len > BODY_MAX) {
        return NULL;
    }
    char *b = calloc(1, req->content_len + 1);
    size_t got = 0;
    int timeouts = 0;
    while (b && got < req->content_len) {
        int r = httpd_req_recv(req, b + got, req->content_len - got);
        if (r == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 3) {
            continue; /* a client that stalls is dropped after 3 receive timeouts */
        }
        if (r <= 0) {
            memset(b, 0, req->content_len + 1);
            free(b);
            return NULL;
        }
        got += r;
    }
    *len = req->content_len + 1;
    return b;
}
static void free_body(char *b, size_t len)
{
    if (b) {
        memset(b, 0, len); /* it may hold a secret, NULs included */
        free(b);
    }
}

static const char *volatile s_why = "web settings";
static void restart_cb(void *arg)
{
    (void)arg;
    diag_restart(s_why);
}
static void restart_soon(const char *why)
{
    static esp_timer_handle_t t;
    s_why = why; /* the latest reason wins */
    if (!t) {
        const esp_timer_create_args_t a = {.callback = restart_cb, .name = "web_restart"};
        esp_timer_create(&a, &t);
    }
    esp_timer_stop(t);
    esp_timer_start_once(t, 1500 * 1000);
}

/* applies a form to a copy of S and publishes it; *restart: the panel must restart for it */
static bool apply_form(const char *body, bool *restart, char *err, size_t n)
{
    settings_t *t = malloc(sizeof *t);
    if (!t) {
        snprintf(err, n, "out of memory");
        return false;
    }
    *t = S;
    bool rs = false;
    bool ok = settings_apply_form(t, body, settings_controls_locked(), &rs, err, n);
    if (ok) {
        bool tz = strcmp(t->tz, S.tz) != 0;
        unsigned what = settings_publish(t);
        settings_save();
        if (tz) {
            setenv("TZ", S.tz, 1);
            tzset();
        }
        if ((what & SET_CH_DISPLAY) && !settings_on_change) {
            bsp_backlight_set(S.bright); /* with the hook, the UI does it (an asleep screen stays asleep) */
        }
        /* map and tiles: live once the hub set the hook, a restart until then */
        rs |= (what & (SET_CH_MAP | SET_CH_TILES)) && !settings_on_change;
    }
    memset(t, 0, sizeof *t);
    free(t);
    *restart = rs;
    return ok;
}

/* ---- settings pages (LAN) ---- */
static esp_err_t get_index(httpd_req_t *req)
{
    AUTH(req);
    return send_page(req, "/index.html");
}

static esp_err_t get_settings(httpd_req_t *req)
{
    AUTH(req);
    char *j = settings_json(&S, settings_controls_locked());
    if (!j) {
        return httpd_resp_send_500(req);
    }
    esp_err_t e = send_json(req, j);
    cJSON_free(j);
    return e;
}

static esp_err_t post_settings(httpd_req_t *req)
{
    AUTH(req);
    size_t blen;
    char *body = read_body(req, &blen);
    if (!body) {
        return send_result(req, false, "request too long or broken", false);
    }
    char err[96];
    bool restart = false;
    bool ok = apply_form(body, &restart, err, sizeof err);
    free_body(body, blen);
    if (ok) {
        ESP_LOGI(TAG, "settings saved%s", restart ? ", restarting" : "");
    }
    esp_err_t e = send_result(req, ok, err, ok && restart);
    if (ok && restart) {
        restart_soon("settings changed");
    }
    return e;
}

static esp_err_t get_discovery(httpd_req_t *req)
{
    AUTH(req);
    const backend_t *b = backend_current();
    if (b && b->discovery_json) {
        size_t n = 16 * 1024;
        char *buf = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (buf) {
            size_t len = b->discovery_json(buf, n);
            esp_err_t e = ESP_FAIL;
            if (len > 0 && len < n) {
                httpd_resp_set_type(req, "application/json");
                e = httpd_resp_send(req, buf, len);
            }
            free(buf);
            if (e == ESP_OK) {
                return e;
            }
        }
    }
    /* nothing discovered: the roles with their defaults, for free-text fields */
    cJSON *o = cJSON_CreateObject();
    cJSON_AddArrayToObject(o, "entities");
    cJSON *roles = cJSON_AddArrayToObject(o, "roles");
    for (int r = 0; r < ER_COUNT; r++) {
        cJSON *x = cJSON_CreateObject();
        cJSON_AddStringToObject(x, "key", roles_default_object_id((erole_t)r));
        cJSON_AddStringToObject(x, "domain", roles_domain((erole_t)r));
        cJSON_AddStringToObject(x, "current", "");
        cJSON_AddItemToArray(roles, x);
    }
    char *t = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    esp_err_t e = send_json(req, t ? t : "{}");
    cJSON_free(t);
    return e;
}

static esp_err_t get_info(httpd_req_t *req)
{
    AUTH(req);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "build", ota_build());
    cJSON_AddNumberToObject(o, "uptime_s", (double)(esp_timer_get_time() / 1000000));
    const backend_t *b = backend_current();
    cJSON_AddStringToObject(o, "backend", b ? b->name : "none");
    /* where counts and history come from: HA's package, or the panel's own store (direct mode, HA without it) */
    cJSON_AddStringToObject(o, "history", b == &BACKEND_HA && !coffee_local_store() ? "home_assistant" : "panel");
    hub_ha_status_t ha;
    hub_ha_status(&ha);
    cJSON_AddBoolToObject(o, "ha_connected", ha.connected);
    cJSON_AddStringToObject(o, "ha_error", ha.error);
    net_status_t n;
    net_status(&n);
    cJSON_AddBoolToObject(o, "wifi_up", n.wifi_up);
    wifi_ap_record_t ap = {0};
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        cJSON_AddNumberToObject(o, "rssi", ap.rssi);
    }
    cJSON_AddNumberToObject(o, "free_internal", heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(o, "largest_internal", heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(o, "free_psram", heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    cJSON_AddBoolToObject(o, "web_on_demand", s_on_demand);
    time_t now = time(NULL);
    cJSON_AddNumberToObject(o, "time", now > 1700000000 ? (double)now : 0);
    char *t = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    esp_err_t e = send_json(req, t ? t : "{}");
    cJSON_free(t);
    return e;
}

static esp_err_t post_restart_now(httpd_req_t *req)
{
    AUTH(req);
    esp_err_t e = send_result(req, true, "", true);
    restart_soon("web settings");
    return e;
}

static esp_err_t post_factory(httpd_req_t *req)
{
    AUTH(req);
    size_t blen;
    char *body = read_body(req, &blen);
    char v[8] = "";
    bool sure = body && form_get(body, "confirm", v, sizeof v) && !strcmp(v, "reset");
    free_body(body, blen);
    if (!sure) {
        return send_result(req, false, "send confirm=reset", false);
    }
    ESP_LOGW(TAG, "factory reset from the web settings");
    settings_reset();
    esp_err_t e = send_result(req, true, "", true);
    restart_soon("factory reset");
    return e;
}

/* ---- setup portal pages ---- */
static esp_err_t get_portal(httpd_req_t *req) { return send_page(req, "/portal.html"); }

static esp_err_t get_scan(httpd_req_t *req)
{
    char *j = portal_scan_json();
    esp_err_t e = send_json(req, j ? j : "[]");
    cJSON_free(j);
    return e;
}

/* {"reopen":true}: the portal of a configured panel, which changes only the Wi-Fi and asks for the web password */
static esp_err_t get_portal_info(httpd_req_t *req)
{
    return send_json(req, portal_reopened() ? "{\"reopen\":true}" : "{\"reopen\":false}");
}

static esp_err_t post_setup(httpd_req_t *req)
{
    char v[160];
    const char *authz = hdr(req, "Authorization", v, sizeof v);
    int st = web_setup_gate(portal_reopened(), web_csrf_req(req), authz, S.web_pass, &s_lockout,
                            esp_timer_get_time() / 1000);
    memset(v, 0, sizeof v);
    if (st) {
        ESP_LOGW(TAG, "setup refused (%d)", st);
        /* no WWW-Authenticate: the page asks for the password itself, the browser shows no dialog */
        httpd_resp_set_status(req, st == 401 ? "401 Unauthorized" : st == 429 ? "429 Too Many Requests" : "403 Forbidden");
        return send_json(req, st == 401   ? "{\"ok\":false,\"error\":\"wrong or missing web settings password\"}"
                              : st == 429 ? "{\"ok\":false,\"error\":\"too many wrong passwords: try again in 30 s\"}"
                              : portal_reopened() && !S.web_pass[0]
                                  ? "{\"ok\":false,\"error\":\"no web settings password is set: a factory reset is needed\"}"
                                  : "{\"ok\":false,\"error\":\"refused: not sent by the setup page\"}");
    }
    size_t blen;
    char *body = read_body(req, &blen);
    char err[96] = "request too long or broken";
    bool ok = body && portal_apply(body, err, sizeof err);
    free_body(body, blen);
    return send_result(req, ok, err, ok);
}

/* any other address: the captive portal's page (phones probe /generate_204, /hotspot-detect.html, ...) */
static esp_err_t captive(httpd_req_t *req, httpd_err_code_t code)
{
    (void)code;
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "http://192.168.4.1/");
    return httpd_resp_send(req, NULL, 0);
}

static bool start(bool portal)
{
    if (s_srv) {
        return true;
    }
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port = 80;
    cfg.stack_size = 6144; /* internal: the handlers write flash (NVS, OTA) */
    cfg.recv_wait_timeout = 10;
    cfg.send_wait_timeout = 10;
    cfg.max_uri_handlers = 16;
    /* lwIP has 10 sockets: the server's own 2 and 3 clients (the oldest closed for a new one) leave room for the
       machine link, the probe, DNS and the portal's DNS */
    cfg.max_open_sockets = 3;
    cfg.lru_purge_enable = true;
    unsigned before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    esp_err_t err = httpd_start(&s_srv, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "cannot start the web server (%s), free internal %u", esp_err_to_name(err), before);
        s_srv = NULL;
        return false;
    }
    s_portal = portal;
    if (portal) {
        const httpd_uri_t uris[] = {
            {.uri = "/", .method = HTTP_GET, .handler = get_portal},
            {.uri = "/api/scan", .method = HTTP_GET, .handler = get_scan},
            {.uri = "/api/setup", .method = HTTP_POST, .handler = post_setup},
            {.uri = "/api/portal", .method = HTTP_GET, .handler = get_portal_info},
        };
        for (size_t i = 0; i < sizeof uris / sizeof uris[0]; i++) {
            httpd_register_uri_handler(s_srv, &uris[i]);
        }
        httpd_register_err_handler(s_srv, HTTPD_404_NOT_FOUND, captive);
    } else {
        const httpd_uri_t uris[] = {
            {.uri = "/", .method = HTTP_GET, .handler = get_index},
            {.uri = "/api/settings", .method = HTTP_GET, .handler = get_settings},
            {.uri = "/api/settings", .method = HTTP_POST, .handler = post_settings},
            {.uri = "/api/discovery", .method = HTTP_GET, .handler = get_discovery},
            {.uri = "/api/info", .method = HTTP_GET, .handler = get_info},
            {.uri = "/api/restart", .method = HTTP_POST, .handler = post_restart_now},
            {.uri = "/api/factory_reset", .method = HTTP_POST, .handler = post_factory},
        };
        for (size_t i = 0; i < sizeof uris / sizeof uris[0]; i++) {
            httpd_register_uri_handler(s_srv, &uris[i]);
        }
        ota_http(s_srv);
        diag_http(s_srv);
    }
    ESP_LOGI(TAG, "%s on port 80 (internal RAM %u -> %u)", portal ? "setup portal" : "web settings", before,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    return true;
}

static void stop(void)
{
    if (s_srv) {
        httpd_stop(s_srv);
        s_srv = NULL;
        ESP_LOGI(TAG, "web settings closed");
    }
}

static void close_cb(void *arg)
{
    (void)arg;
    if (ota_busy()) { /* never in the middle of an update */
        esp_timer_start_once(s_close, 60 * 1000000LL);
        return;
    }
    lock();
    if (s_on_demand && !s_portal) { /* the setup portal's server stays: it is the way back to a network */
        stop();
    }
    unlock();
}

void web_open(int minutes)
{
    lock();
    bool portal = s_portal;
    bool ok = portal || start(false);
    unlock();
    if (!ok || !s_on_demand || portal) {
        return; /* always on, or the setup portal runs (it closes when the Wi-Fi is back): nothing to close */
    }
    if (!s_close) {
        const esp_timer_create_args_t a = {.callback = close_cb, .name = "web_close"};
        esp_timer_create(&a, &s_close);
    }
    esp_timer_stop(s_close);
    if (minutes > 0) {
        esp_timer_start_once(s_close, (int64_t)minutes * 60 * 1000000LL);
        ESP_LOGI(TAG, "web settings open for %d min", minutes);
    }
}

bool web_running(void) { return s_srv != NULL; }
bool web_on_demand(void) { return s_on_demand; }

const char *web_url(void)
{
    if (s_portal || portal_active()) {
        return "http://192.168.4.1/";
    }
    net_status_t n;
    net_status(&n);
    if (!n.wifi_up || !S.hostname[0]) {
        return "";
    }
    snprintf(s_url, sizeof s_url, "http://%s.local/", S.hostname);
    return s_url;
}

void web_start_portal(void)
{
    lock();
    if (s_srv && !s_portal) {
        stop(); /* the settings pages give way to the setup pages */
    }
    start(true);
    unlock();
}

void web_stop_portal(void)
{
    lock();
    if (s_srv && s_portal) {
        stop();
        s_portal = false;
    }
    if (!s_on_demand) {
        start(false);
    }
    unlock();
}

/* the RAM rule (design 10): measured with the link up and the server on */
static void auto_task(void *arg)
{
    (void)arg;
    for (int s = 0; s < 90; s++) { /* the link first: up to 90 s */
        hub_ha_status_t ha;
        hub_ha_status(&ha);
        net_status_t n;
        net_status(&n);
        if ((S.mode == 1 && ha.connected) || (S.mode != 1 && n.wifi_up && s >= 20)) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    lock();
    bool ok = start(false);
    unlock();
    vTaskDelay(pdMS_TO_TICKS(3000));
    unsigned free_int = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    unsigned largest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    if (!ok || free_int < MIN_FREE) {
        lock();
        s_on_demand = true;
        stop();
        unlock();
        ESP_LOGW(TAG, "free internal RAM %u (largest %u) with the server on, under %u: web settings on demand only", free_int,
                 largest, MIN_FREE);
    } else {
        ESP_LOGI(TAG, "free internal RAM %u (largest %u) with the server on: web settings stay on at %s", free_int, largest,
                 web_url());
    }
    vTaskDelete(NULL);
}

void web_auto(void)
{
    xTaskCreate(auto_task, "web_auto", 3072, NULL, 2, NULL);
}

void web_console(const char *a, const char *b)
{
    if (a && !strcmp(a, "open")) {
        web_open(b ? atoi(b) : 10);
    } else if (a && !strcmp(a, "close")) {
        lock();
        stop();
        unlock();
    }
    printf("web %s%s, %s, url %s, free internal %u (largest %u)\n", s_srv ? "on" : "off",
           s_srv && s_portal ? " (setup portal)" : "", s_on_demand ? "on demand" : "always on", web_url(),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
}

void web_cfg_console(const char *a, const char *b)
{
    if (!a || !strcmp(a, "show")) {
        char *j = settings_json(&S, settings_controls_locked());
        printf("%s\n", j ? j : "out of memory");
        cJSON_free(j);
    } else if (!strcmp(a, "set") && b) {
        char err[96];
        bool restart = false;
        if (apply_form(b, &restart, err, sizeof err)) {
            printf("saved%s\n", restart ? " (restart to apply)" : "");
        } else {
            printf("refused: %s\n", err);
        }
    } else if (!strcmp(a, "reset") || !strcmp(a, "conf") || !strcmp(a, "wifi")) {
        settings_reset();
        if (strcmp(a, "reset")) {
            settings_t *t = calloc(1, sizeof *t);
            if (t) {
                *t = S;
                t->hostname[0] = 0; /* panel.conf NET_HOSTNAME first; empty, the next boot adds the MAC suffix */
                settings_seed_conf(t);
                if (!strcmp(a, "conf")) {
                    S = *t;
                } else {
                    memcpy(S.wifi_ssid, t->wifi_ssid, sizeof S.wifi_ssid);
                    memcpy(S.wifi_pass, t->wifi_pass, sizeof S.wifi_pass);
                }
                memset(t, 0, sizeof *t);
                free(t);
            }
            settings_save();
        }
        printf("settings %s, restarting\n", !strcmp(a, "reset") ? "reset" : "seeded from panel.conf");
        restart_soon("console cfg");
    } else {
        printf("cfg [show | set <form> | reset | conf | wifi]\n");
    }
}
