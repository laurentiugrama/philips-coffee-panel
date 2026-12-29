#include "diag.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_attr.h"
#include "esp_cpu_utils.h"
#include "esp_debug_helpers.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_private/panic_internal.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "backend.h"
#include "direct.h"
#include "hub.h"
#include "net.h"
#include "ota.h"
#include "web.h"
#include "panel_build.h"
#include "xtensa_context.h"
#define LOG_SIZE (128 * 1024) /* about 2500 lines, a day of a quiet panel (48 KB held only an hour of a noisy one) */
#define LOG_LINE 200
#define MIN_MS (60 * 1000)
/* self-repair while Home Assistant is unreachable, each step once per outage */
#define HEAL_CLIENT_MS (2 * MIN_MS)   /* a fresh websocket client */
#define HEAL_WIFI_MS (10 * MIN_MS)    /* leave and join the access point: new association, new ARP */
#define HEAL_RESTART_MS (30 * MIN_MS) /* restart; doubled after each restart in a row that did not help, up to 4 h */
#define RTC_MAGIC 0xD1A6B007u
#define CRASH_MAGIC 0xC4A54ED1u
#define CRASH_PCS 16
static const char *TAG = "diag";

/* survives esp_restart and a crash: why the panel restarted, and how many self-repair restarts did not bring HA
   back. The last thing in .rtc_noinit, so the fields added below move nothing that an older build reads. */
static RTC_NOINIT_ATTR struct {
    uint32_t magic, heals;
    char why[48]; /* after a crash "crash <task> <pc> <pc> ...", pcs without their leading 4: what a build from before
                     2026-11-08 logs as "diag: restarted: ..." when a new build crashes and the old one comes back */
    /* since 2026-11-08 */
    uint32_t crash_magic;
    char crash_build[12]; /* app_elf_sha256, the first 9 hex digits, as the OTA tool shows it */
    char crash_task[16];
    char crash_reason[80];
    uint32_t crash_pc[CRASH_PCS];
} s_rtc;
static char s_last_why[48];
static struct {
    bool seen;
    char build[12], task[16], reason[80];
    uint32_t pc[CRASH_PCS];
} s_crash; /* the crash that ended the previous run, if one did */

static char *s_ring;
static size_t s_pos;
static bool s_full;
static portMUX_TYPE s_ring_lock = portMUX_INITIALIZER_UNLOCKED;
static vprintf_like_t s_prev;

static struct {
    int step;
    int64_t at;
} s_heal;

/*
 * Panic handler wrapper (-Wl,--wrap=esp_panic_handler, main/CMakeLists.txt): keeps where it crashed in RTC memory,
 * for /status after the restart. The port handler has turned the flash cache back on by now. No printf here.
 */
void __real_esp_panic_handler(panic_info_t *info);
static IRAM_ATTR char *put_str(char *at, char *end, const char *str)
{
    while (str && *str && at < end) {
        *at++ = *str++;
    }
    *at = 0;
    return at;
}
static IRAM_ATTR char *put_hex(char *at, char *end, uint32_t v, int digits)
{
    for (int i = digits - 1; i >= 0 && at < end; i--) {
        *at++ = "0123456789abcdef"[(v >> (4 * i)) & 0xF];
    }
    *at = 0;
    return at;
}
void IRAM_ATTR __wrap_esp_panic_handler(panic_info_t *info)
{
    const XtExcFrame *f = info->frame;
    int n = 0;
    if (f) {
        esp_backtrace_frame_t fr = {.pc = f->pc, .sp = f->a1, .next_pc = f->a0, .exc_frame = (void *)f};
        s_rtc.crash_pc[n++] = esp_cpu_process_stack_pc(fr.pc);
        while (n < CRASH_PCS && fr.next_pc && esp_backtrace_get_next_frame(&fr)) {
            s_rtc.crash_pc[n++] = esp_cpu_process_stack_pc(fr.pc);
        }
    }
    for (int i = n; i < CRASH_PCS; i++) {
        s_rtc.crash_pc[i] = 0;
    }
    const uint8_t *sha = esp_app_get_description()->app_elf_sha256;
    char *b = s_rtc.crash_build, *b_end = b + sizeof(s_rtc.crash_build) - 1;
    for (int i = 0; i < 5; i++) {
        b = put_hex(b, b_end, sha[i], 2);
    }
    s_rtc.crash_build[9] = 0;
    TaskHandle_t task = xTaskGetCurrentTaskHandleForCore(info->core);
    put_str(s_rtc.crash_task, s_rtc.crash_task + sizeof(s_rtc.crash_task) - 1, task ? pcTaskGetName(task) : "?");
    char *r = s_rtc.crash_reason, *r_end = r + sizeof(s_rtc.crash_reason) - 1;
    if (g_panic_abort && g_panic_abort_details) {
        put_str(r, r_end, g_panic_abort_details); /* "assert failed: file:line ..." or "abort() was called ..." */
    } else {
        r = put_str(r, r_end, info->reason);
        if (info->description) {
            r = put_str(r, r_end, ": ");
            put_str(r, r_end, info->description);
        }
    }
    s_rtc.crash_magic = CRASH_MAGIC;
    char *w = s_rtc.why, *w_end = w + sizeof(s_rtc.why) - 1;
    w = put_str(w, w_end, "crash ");
    char name[8];
    put_str(name, name + 7, s_rtc.crash_task);
    w = put_str(w, w_end, name);
    for (int i = 0; i < n && w_end - w >= 8; i++) {
        w = put_str(w, w_end, " ");
        w = put_hex(w, w_end, s_rtc.crash_pc[i], 7);
    }
    s_rtc.magic = RTC_MAGIC;
    __real_esp_panic_handler(info);
}

static int log_vprintf(const char *fmt, va_list ap)
{
    char line[LOG_LINE];
    va_list copy;
    va_copy(copy, ap);
    int n = vsnprintf(line, sizeof(line), fmt, copy);
    va_end(copy);
    if (n > 0 && s_ring) {
        if (n >= LOG_LINE) {
            n = LOG_LINE - 1;
            line[n - 1] = '\n';
        }
        taskENTER_CRITICAL(&s_ring_lock);
        size_t first = LOG_SIZE - s_pos < (size_t)n ? LOG_SIZE - s_pos : (size_t)n;
        memcpy(s_ring + s_pos, line, first);
        memcpy(s_ring, line + first, n - first);
        s_pos += n;
        if (s_pos >= LOG_SIZE) {
            s_pos -= LOG_SIZE;
            s_full = true;
        }
        taskEXIT_CRITICAL(&s_ring_lock);
    }
    return s_prev(fmt, ap);
}
void diag_log_start(void)
{
    if (s_rtc.magic == RTC_MAGIC) {
        s_rtc.why[sizeof(s_rtc.why) - 1] = 0;
        strlcpy(s_last_why, s_rtc.why, sizeof(s_last_why));
    } else {
        s_rtc.heals = 0;
    }
    if (s_rtc.crash_magic == CRASH_MAGIC) {
        s_crash.seen = true;
        strlcpy(s_crash.build, s_rtc.crash_build, sizeof(s_crash.build));
        strlcpy(s_crash.task, s_rtc.crash_task, sizeof(s_crash.task));
        strlcpy(s_crash.reason, s_rtc.crash_reason, sizeof(s_crash.reason));
        memcpy(s_crash.pc, s_rtc.crash_pc, sizeof(s_crash.pc));
    }
    s_rtc.crash_magic = 0;
    s_rtc.magic = RTC_MAGIC;
    s_rtc.why[0] = 0;
    s_ring = heap_caps_malloc(LOG_SIZE, MALLOC_CAP_SPIRAM);
    s_prev = esp_log_set_vprintf(log_vprintf);
}
/* the log in order, oldest line first; free() it. Copied outside the lock: 128 KB would keep interrupts off for
   milliseconds. Lines logged meanwhile can overwrite the oldest bytes, which get_log skips. */
#define LOG_SKIP 2048
static char *log_copy(size_t *len)
{
    char *out = heap_caps_malloc(LOG_SIZE, MALLOC_CAP_SPIRAM);
    if (!out || !s_ring) {
        free(out);
        return NULL;
    }
    taskENTER_CRITICAL(&s_ring_lock);
    size_t pos = s_pos;
    bool full = s_full;
    taskEXIT_CRITICAL(&s_ring_lock);
    if (full) {
        memcpy(out, s_ring + pos, LOG_SIZE - pos);
        memcpy(out + LOG_SIZE - pos, s_ring, pos);
        *len = LOG_SIZE;
    } else {
        memcpy(out, s_ring, pos);
        *len = pos;
    }
    return out;
}

void diag_restart_why(const char *why)
{
    strlcpy(s_rtc.why, why, sizeof(s_rtc.why));
}
void diag_restart(const char *why)
{
    ESP_LOGW(TAG, "restarting: %s", why);
    diag_restart_why(why);
    vTaskDelay(pdMS_TO_TICKS(300));
    esp_restart();
}
static const char *reset_text(void)
{
    static char text[80];
    switch (esp_reset_reason()) {
    case ESP_RST_POWERON:
        return "power on";
    case ESP_RST_SW:
        snprintf(text, sizeof(text), "restart (%s)", s_last_why[0] ? s_last_why : "console or update tool");
        return text;
    case ESP_RST_PANIC:
        return "crash";
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT:
        return "watchdog";
    case ESP_RST_BROWNOUT:
        return "power dip";
    case ESP_RST_USB:
        return "USB";
    default:
        snprintf(text, sizeof(text), "reset %d", (int)esp_reset_reason());
        return text;
    }
}
/* seconds since a model_now_ms() moment, -1 when it never happened */
static double ago(int64_t ms)
{
    return ms ? (double)((model_now_ms() - ms) / 1000) : -1;
}
static void add_reach(cJSON *o, const char *name, const net_reach_t *r)
{
    cJSON *x = cJSON_AddObjectToObject(o, name);
    cJSON_AddBoolToObject(x, "ok", r->ok);
    cJSON_AddNumberToObject(x, "for_s", ago(r->since_ms));
    cJSON_AddNumberToObject(x, "errno", r->err);
}
static char *status_json(void)
{
    cJSON *o = cJSON_CreateObject();
    char text[40];
    cJSON_AddStringToObject(o, "build", PANEL_BUILD);
    cJSON_AddStringToObject(o, "version", esp_app_get_description()->version);
    cJSON_AddStringToObject(o, "partition", esp_ota_get_running_partition()->label);
    cJSON_AddNumberToObject(o, "uptime_s", (double)(model_now_ms() / 1000));
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    if (tm.tm_year >= 125) {
        strftime(text, sizeof(text), "%Y-%m-%d %H:%M:%S", &tm);
        cJSON_AddStringToObject(o, "time", text);
    }
    cJSON_AddStringToObject(o, "reset", reset_text());
    if (s_crash.seen) {
        cJSON *c = cJSON_AddObjectToObject(o, "crash");
        cJSON_AddStringToObject(c, "build", s_crash.build);
        cJSON_AddStringToObject(c, "task", s_crash.task);
        cJSON_AddStringToObject(c, "reason", s_crash.reason);
        char bt[CRASH_PCS * 11 + 1] = "";
        for (int i = 0, at = 0; i < CRASH_PCS && s_crash.pc[i]; i++) {
            at += snprintf(bt + at, sizeof(bt) - at, "%s0x%08lx", i ? " " : "", (unsigned long)s_crash.pc[i]);
        }
        cJSON_AddStringToObject(c, "backtrace", bt);
    }
    cJSON *mem = cJSON_AddObjectToObject(o, "memory");
    cJSON_AddNumberToObject(mem, "internal", heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(mem, "internal_min", heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(mem, "psram", heap_caps_get_free_size(MALLOC_CAP_SPIRAM));

    net_status_t n;
    net_status(&n);
    wifi_ap_record_t ap = {0};
    bool joined = esp_wifi_sta_get_ap_info(&ap) == ESP_OK;
    cJSON *w = cJSON_AddObjectToObject(o, "wifi");
    cJSON_AddBoolToObject(w, "connected", joined && n.wifi_up);
    cJSON_AddNumberToObject(w, "for_s", ago(n.wifi_since));
    if (joined) {
        cJSON_AddNumberToObject(w, "rssi", ap.rssi);
        cJSON_AddNumberToObject(w, "channel", ap.primary);
        snprintf(text, sizeof(text), "%02x:%02x:%02x:%02x:%02x:%02x", ap.bssid[0], ap.bssid[1], ap.bssid[2], ap.bssid[3], ap.bssid[4], ap.bssid[5]);
        cJSON_AddStringToObject(w, "access_point", text);
    }
    cJSON_AddNumberToObject(w, "drops", n.wifi_drops);
    cJSON_AddNumberToObject(w, "last_reason", n.wifi_reason);

    cJSON *a = cJSON_AddObjectToObject(o, "address");
    esp_netif_ip_info_t ip = {0};
    esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (sta && esp_netif_get_ip_info(sta, &ip) == ESP_OK) {
        snprintf(text, sizeof(text), IPSTR, IP2STR(&ip.ip));
        cJSON_AddStringToObject(a, "ip", text);
        snprintf(text, sizeof(text), IPSTR, IP2STR(&ip.gw));
        cJSON_AddStringToObject(a, "gateway", text);
    }
    cJSON_AddStringToObject(a, "mode", n.mode == NET_FIXED ? "fixed" : n.mode == NET_DHCP_CONFLICT ? "router (fixed one taken)" : "router");
    cJSON_AddNumberToObject(a, "conflicts", n.conflicts);

    cJSON *r = cJSON_AddObjectToObject(o, "reach");
    add_reach(r, "router", &n.gateway);
    add_reach(r, "home", &n.home);
    add_reach(r, "internet", &n.internet);

    hub_ha_status_t h;
    hub_ha_status(&h);
    cJSON *ha = cJSON_AddObjectToObject(o, "home");
    cJSON_AddBoolToObject(ha, "connected", h.connected);
    cJSON_AddNumberToObject(ha, "for_s", h.since_ms ? ago(h.since_ms) : (double)(model_now_ms() / 1000));
    cJSON_AddNumberToObject(ha, "connects", h.connects);
    cJSON_AddNumberToObject(ha, "losses", h.losses);
    cJSON_AddNumberToObject(ha, "errors", h.errors);
    cJSON_AddStringToObject(ha, "last_error", h.error);
    cJSON_AddNumberToObject(ha, "round_trip_ms", h.rtt_last);
    cJSON_AddNumberToObject(ha, "round_trip_avg_ms", h.rtt_avg);
    cJSON_AddNumberToObject(ha, "pings_lost", h.pings_lost);
    cJSON_AddNumberToObject(ha, "pings_in_row", h.pings_in_row);
    cJSON_AddNumberToObject(ha, "heard_s", ago(h.heard_ms)); /* seconds since HA's last message, -1 = never */

    cJSON *x = cJSON_AddObjectToObject(o, "repair");
    static const char *const steps[] = {"none", "new connection to Home Assistant", "Wi-Fi joined again"};
    cJSON_AddStringToObject(x, "last_step", steps[s_heal.step < 3 ? s_heal.step : 0]);
    cJSON_AddNumberToObject(x, "for_s", ago(s_heal.at));
    cJSON_AddNumberToObject(x, "restarts_in_a_row", s_rtc.heals);
    char *out = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    return out;
}
void diag_status_print(void)
{
    char *s = status_json();
    printf("%s\n", s ? s : "out of memory");
    cJSON_free(s);
}

static esp_err_t get_status(httpd_req_t *req)
{
    if (!ota_key_ok(req)) {
        return web_deny(req); /* the network details (access point, addresses, errors) need the password */
    }
    char *s = status_json();
    if (!s) {
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }
    ota_seen();
    httpd_resp_set_type(req, "application/json");
    esp_err_t err = httpd_resp_sendstr(req, s);
    cJSON_free(s);
    return err;
}
static esp_err_t get_log(httpd_req_t *req)
{
    if (!ota_key_ok(req)) {
        return web_deny(req); /* 401, 403 (CSRF) or 429 (lock-out) */
    }
    size_t len = 0;
    char *text = log_copy(&len);
    if (!text) {
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }
    httpd_resp_set_type(req, "text/plain");
    /* starts at a whole line once the ring has wrapped */
    size_t at = 0;
    if (len == LOG_SIZE) {
        at = LOG_SKIP;
        while (at < len && text[at] != '\n') {
            at++;
        }
        at++;
    }
    esp_err_t err = ESP_OK;
    for (; at < len && err == ESP_OK; at += 4096) {
        err = httpd_resp_send_chunk(req, text + at, len - at < 4096 ? len - at : 4096);
    }
    free(text);
    return err == ESP_OK ? httpd_resp_send_chunk(req, NULL, 0) : err;
}
static esp_err_t post_restart(httpd_req_t *req)
{
    if (!ota_key_ok(req)) {
        return web_deny(req); /* 401, 403 (CSRF) or 429 (lock-out) */
    }
    httpd_resp_sendstr(req, "restarting\n");
    diag_restart("asked over Wi-Fi");
    return ESP_OK;
}
static esp_err_t post_test(httpd_req_t *req)
{
    if (!ota_key_ok(req)) {
        return web_deny(req); /* 401, 403 (CSRF) or 429 (lock-out) */
    }
    char query[40] = "", what[16] = "";
    httpd_req_get_url_query_str(req, query, sizeof(query));
    httpd_query_key_value(query, "what", what, sizeof(what));
    if (!hub_ha_test(what)) {
        httpd_resp_set_status(req, "409 Conflict");
        return httpd_resp_sendstr(req, "not connected to Home Assistant, or no such test (ha_close, ha_deaf)\n");
    }
    return httpd_resp_sendstr(req, "started\n");
}
void diag_http(void *server)
{
    static const httpd_uri_t uris[] = {
        {.uri = "/status", .method = HTTP_GET, .handler = get_status},
        {.uri = "/log", .method = HTTP_GET, .handler = get_log},
        {.uri = "/restart", .method = HTTP_POST, .handler = post_restart},
        {.uri = "/test", .method = HTTP_POST, .handler = post_test},
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
        httpd_register_uri_handler((httpd_handle_t)server, &uris[i]);
    }
}

static void heal(int step, const char *who, const char *what, int64_t down)
{
    s_heal.step = step;
    s_heal.at = model_now_ms();
    ESP_LOGW(TAG, "%s unreachable for %d min: %s", who, (int)(down / MIN_MS), what);
}
/* The active backend's link: Home Assistant's, or the coffee machine's in direct mode. false: nothing to watch (demo,
   or no backend yet). */
static bool backend_link(bool *connected, int64_t *since_ms, int64_t *heard_ms, const char **who)
{
    const backend_t *b = backend_current();
    if (b == &BACKEND_HA) {
        hub_ha_status_t h;
        hub_ha_status(&h);
        *connected = h.connected, *since_ms = h.since_ms, *heard_ms = h.heard_ms, *who = "Home Assistant";
        return true;
    }
    if (b == &BACKEND_DIRECT) {
        direct_status_t d;
        direct_status(&d);
        *connected = d.connected, *since_ms = d.since_ms, *heard_ms = d.heard_ms, *who = "The coffee machine";
        return true;
    }
    return false;
}
static void heal_task(void *arg)
{
    int step = 0;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(5000));
        struct { bool connected; int64_t since_ms, heard_ms; } h;
        const char *who;
        if (!backend_link(&h.connected, &h.since_ms, &h.heard_ms, &who)) {
            step = 0;
            continue;
        }
        int64_t now = model_now_ms();
        /* connected is what the client believes; HA answers a ping every 10 s (the ESPHome client pings after 20 s of
           silence), so 2 min without a word is a stuck connection (seen 2026-11-08 before the client handled HA closing
           the socket) */
        bool silent = h.connected && now - h.heard_ms > HEAL_CLIENT_MS;
        if (h.connected && !silent) {
            step = 0;
            s_rtc.heals = 0;
            continue;
        }
        if (ota_busy()) {
            continue;
        }
        int64_t down = silent ? now - h.heard_ms : now - h.since_ms; /* since HA's last word, the loss, or boot */
        int64_t restart_ms = HEAL_RESTART_MS << (s_rtc.heals < 3 ? s_rtc.heals : 3);
        net_status_t n;
        net_status(&n);
        /* on Wi-Fi but the router silent: the access point (an extender translating addresses) has lost track of the
           panel, so a new association helps more than a new HA connection */
        bool router_lost = n.wifi_up && !n.gateway.ok && n.gateway.since_ms && now - n.gateway.since_ms > HEAL_CLIENT_MS &&
                           !n.internet.ok; /* the internet answering means the router forwards: only its own ports are shut */
        if (step < 1 && !router_lost && down > HEAL_CLIENT_MS && n.wifi_up) {
            step = 1;
            heal(1, who, "new connection", down);
            if (backend_current() == &BACKEND_HA) hub_ha_reconnect();
            else direct_reconnect();
        } else if (step < 2 && (down > HEAL_WIFI_MS || router_lost)) {
            step = 2;
            heal(2, who, router_lost ? "joining Wi-Fi again (on Wi-Fi but the router does not answer)" : "joining Wi-Fi again", down);
            net_wifi_reconnect();
        } else if (down > restart_ms) {
            heal(0, who, "restarting", down);
            s_rtc.heals++;
            char why[48];
            snprintf(why, sizeof(why), "%s unreachable %d min", who, (int)(down / MIN_MS));
            diag_restart(why);
        }
    }
}
void diag_start(void)
{
    if (s_crash.seen) {
        ESP_LOGW(TAG, "the last run crashed (build %s, task %s): %s", s_crash.build, s_crash.task, s_crash.reason);
    } else if (s_last_why[0]) {
        ESP_LOGI(TAG, "restarted: %s", s_last_why);
    }
    xTaskCreate(heal_task, "heal", 4096, NULL, 2, NULL);
}
