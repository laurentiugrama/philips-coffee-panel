/* Setup portal (design 7.5): an open access point CoffeePanel-XXXX, a DNS server that answers every name with the
   panel's address (phones then show the setup page by themselves), and the setup pages (web.c). It shows no stored
   value: the form is empty and secrets are only written. */
#include "portal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "diag.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "mdns.h"
#include "net.h"
#include "settings.h"
#include "web.h"
#include "web_api.h"
static const char *TAG = "portal";
static char s_ap[24];
static volatile portal_step_t s_step;
static int s_clients;
static esp_netif_t *s_ap_netif;
static volatile bool s_dns_on;
static bool s_reopened; /* opened by the watch on a configured panel whose Wi-Fi failed */
#define REOPEN_MS (5 * 60 * 1000)

bool portal_active(void) { return s_step != PORTAL_OFF; }
bool portal_reopened(void) { return s_reopened; }
const char *portal_ap_name(void) { return s_ap; }
portal_step_t portal_step(void) { return s_step; }

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_AP_STACONNECTED) {
        s_clients++;
        if (s_step == PORTAL_WAITING) {
            s_step = PORTAL_CLIENT;
        }
        ESP_LOGI(TAG, "a device joined %s", s_ap);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_AP_STADISCONNECTED) {
        if (s_clients > 0) {
            s_clients--;
        }
        if (!s_clients && s_step == PORTAL_CLIENT) {
            s_step = PORTAL_WAITING;
        }
    } else if (base == WIFI_EVENT && (id == WIFI_EVENT_STA_START || id == WIFI_EVENT_STA_DISCONNECTED)) {
        if (S.wifi_ssid[0]) {
            esp_wifi_connect(); /* the Wi-Fi already set: the setup pages answer there too */
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *e = data;
        ESP_LOGI(TAG, "setup pages also on the Wi-Fi at " IPSTR, IP2STR(&e->ip_info.ip));
    }
}

/* every A question gets 192.168.4.1; anything else an empty answer. Only on the access point: with the home Wi-Fi
   joined too, its devices keep their own DNS. */
static void dns_task(void *arg)
{
    (void)arg;
    esp_netif_ip_info_t ip = {0};
    esp_netif_get_ip_info(s_ap_netif, &ip);
    int s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(53), .sin_addr.s_addr = ip.ip.addr};
    struct timeval tv = {.tv_sec = 1};
    if (s < 0 || bind(s, (struct sockaddr *)&a, sizeof a) < 0) {
        ESP_LOGE(TAG, "DNS: cannot listen on port 53");
        if (s >= 0) {
            close(s);
        }
        s_dns_on = false;
        vTaskDelete(NULL);
    }
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    uint8_t buf[512];
    while (s_dns_on) {
        struct sockaddr_in from;
        socklen_t fl = sizeof from;
        int n = recvfrom(s, buf, sizeof buf - 16, 0, (struct sockaddr *)&from, &fl);
        if (n < 12 || (buf[2] & 0x80) || ((buf[2] >> 3) & 0xF) != 0 || buf[4] != 0 || buf[5] != 1) {
            continue; /* a timeout, or not a standard query with one question */
        }
        int q = 12;
        while (q < n && buf[q]) {
            q += buf[q] + 1;
        }
        if (q + 5 > n) {
            continue;
        }
        bool a_rec = buf[q + 1] == 0 && buf[q + 2] == 1;
        int end = q + 5; /* the question ends here: answers follow it, the rest (EDNS) is dropped */
        buf[2] = 0x84 | (buf[2] & 0x01); /* response, authoritative, RD copied */
        buf[3] = 0x80;                  /* RA, no error */
        buf[6] = 0;
        buf[7] = a_rec;
        buf[8] = buf[9] = buf[10] = buf[11] = 0;
        if (a_rec) {
            const uint8_t ans[] = {0xC0, 0x0C, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4, 192, 168, 4, 1};
            memcpy(buf + end, ans, sizeof ans);
            end += sizeof ans;
        }
        sendto(s, buf, end, 0, (struct sockaddr *)&from, fl);
    }
    close(s);
    vTaskDelete(NULL);
}

char *portal_scan_json(void)
{
    static int64_t last;
    static char *cached;
    if (cached && esp_timer_get_time() - last < 10 * 1000000LL) {
        return strdup(cached); /* cJSON_free is free here */
    }
    wifi_scan_config_t sc = {.show_hidden = false};
    if (esp_wifi_scan_start(&sc, true) != ESP_OK) {
        return NULL;
    }
    uint16_t n = 20;
    wifi_ap_record_t *r = calloc(n, sizeof *r);
    if (!r || esp_wifi_scan_get_ap_records(&n, r) != ESP_OK) {
        free(r);
        esp_wifi_clear_ap_list();
        return NULL;
    }
    cJSON *arr = cJSON_CreateArray();
    for (int i = 0; i < n; i++) {
        bool dup = !r[i].ssid[0];
        for (int j = 0; j < i && !dup; j++) {
            dup = !strcmp((char *)r[i].ssid, (char *)r[j].ssid); /* sorted by signal: the strongest stays */
        }
        if (dup) {
            continue;
        }
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "ssid", (char *)r[i].ssid);
        cJSON_AddNumberToObject(o, "rssi", r[i].rssi);
        cJSON_AddBoolToObject(o, "lock", r[i].authmode != WIFI_AUTH_OPEN);
        cJSON_AddItemToArray(arr, o);
    }
    free(r);
    char *t = cJSON_PrintUnformatted(arr);
    cJSON_Delete(arr);
    free(cached);
    cached = t ? strdup(t) : NULL;
    last = esp_timer_get_time();
    return t;
}

static void restart_cb(void *arg)
{
    (void)arg;
    diag_restart("setup done");
}

bool portal_apply(const char *body, char *err, size_t n)
{
    settings_t *t = malloc(sizeof *t);
    if (!t) {
        snprintf(err, n, "out of memory");
        return false;
    }
    *t = S;
    bool wifi_only = s_reopened;
    /* first setup: starts without any stored secret; reopened: the Wi-Fi only, the rest kept */
    bool ok = wifi_only ? settings_apply_wifi(t, body, err, n) : settings_apply_setup(t, body, err, n);
    if (ok) {
        settings_publish(t);
        settings_save();
        s_step = PORTAL_SAVING;
        ESP_LOGI(TAG, "%s saved (mode %s), restarting", wifi_only ? "new Wi-Fi" : "setup",
                 S.mode == 1 ? "Home Assistant" : "direct");
        static esp_timer_handle_t tm;
        if (!tm) {
            const esp_timer_create_args_t a = {.callback = restart_cb, .name = "setup_done"};
            esp_timer_create(&a, &tm);
        }
        esp_timer_start_once(tm, 1500 * 1000);
    } else {
        ESP_LOGW(TAG, "setup refused: %s", err);
    }
    memset(t, 0, sizeof *t);
    free(t);
    return ok;
}

/* the access point, its DNS and the setup pages; the station keeps its own state */
static void open_ap(void)
{
    if (!s_ap_netif) {
        s_ap_netif = esp_netif_create_default_wifi_ap();
    }
    if (!s_ap[0]) {
        uint8_t mac[6] = {0};
        esp_read_mac(mac, ESP_MAC_WIFI_STA);
        snprintf(s_ap, sizeof s_ap, "CoffeePanel-%02X%02X", mac[4], mac[5]);
    }
    wifi_config_t ap = {.ap = {.channel = 1, .max_connection = 2, .authmode = WIFI_AUTH_OPEN}};
    strlcpy((char *)ap.ap.ssid, s_ap, sizeof ap.ap.ssid);
    ap.ap.ssid_len = strlen(s_ap);
    static bool events;
    if (!events) { /* the station's events stay with net.c */
        events = true;
        esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_AP_STACONNECTED, on_event, NULL);
        esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_AP_STADISCONNECTED, on_event, NULL);
    }
    esp_wifi_set_mode(WIFI_MODE_APSTA);
    esp_wifi_set_config(WIFI_IF_AP, &ap);
    s_clients = 0;
    s_step = PORTAL_WAITING;
    if (!s_dns_on) {
        s_dns_on = true;
        xTaskCreate(dns_task, "dns", 3072, NULL, 3, NULL);
    }
    web_start_portal();
}

static void close_ap(void)
{
    s_dns_on = false; /* the DNS task ends within 1 s */
    s_step = PORTAL_OFF;
    esp_wifi_set_mode(WIFI_MODE_STA);
    web_stop_portal();
    s_reopened = false; /* only now: until the portal's server is stopped, /api/setup keeps asking for the password */
    ESP_LOGI(TAG, "Wi-Fi back: setup portal closed");
}

/* design 7.5: a configured panel without Wi-Fi for 5 min opens the portal (the station keeps retrying, slower);
   the portal closes when the station joins again */
static void watch_cb(void *arg)
{
    (void)arg;
    static int64_t down_since;
    net_status_t n;
    net_status(&n);
    int64_t now = esp_timer_get_time() / 1000;
    if (n.wifi_up) {
        down_since = 0;
        if (s_reopened && s_step != PORTAL_SAVING) {
            close_ap();
        }
        return;
    }
    if (!down_since) {
        down_since = now;
    }
    if (!s_reopened && s_step == PORTAL_OFF && now - down_since >= REOPEN_MS) {
        s_reopened = true;
        open_ap();
        ESP_LOGW(TAG, "no Wi-Fi for 5 min: setup portal open for a new Wi-Fi, join %s and open http://192.168.4.1/ "
                      "(the web settings password is asked; other settings are kept)", s_ap);
    }
}

void portal_watch(void)
{
    static esp_timer_handle_t t;
    if (!t) {
        const esp_timer_create_args_t a = {.callback = watch_cb, .name = "portal_watch"};
        esp_timer_create(&a, &t);
        esp_timer_start_periodic(t, 10 * 1000000LL);
    }
}

void portal_start(void)
{
    net_wifi_init();
    s_ap_netif = esp_netif_create_default_wifi_ap();
    esp_netif_t *sta = esp_netif_create_default_wifi_sta(); /* scans, and the Wi-Fi already set */
    esp_netif_set_hostname(sta, S.hostname);
    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(s_ap, sizeof s_ap, "CoffeePanel-%02X%02X", mac[4], mac[5]);
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL);
    wifi_config_t ap = {.ap = {.channel = 1, .max_connection = 2, .authmode = WIFI_AUTH_OPEN}};
    strlcpy((char *)ap.ap.ssid, s_ap, sizeof ap.ap.ssid);
    ap.ap.ssid_len = strlen(s_ap);
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap));
    if (S.wifi_ssid[0]) {
        wifi_config_t st = {0};
        strlcpy((char *)st.sta.ssid, S.wifi_ssid, sizeof st.sta.ssid);
        strlcpy((char *)st.sta.password, S.wifi_pass, sizeof st.sta.password);
        esp_wifi_set_config(WIFI_IF_STA, &st);
    }
    ESP_ERROR_CHECK(esp_wifi_start());
    if (mdns_init() == ESP_OK) {
        mdns_hostname_set(S.hostname);
        mdns_instance_name_set("Coffee panel setup");
    }
    s_dns_on = true;
    xTaskCreate(dns_task, "dns", 3072, NULL, 3, NULL);
    s_step = PORTAL_WAITING;
    web_start_portal();
    ESP_LOGI(TAG, "setup mode: join the Wi-Fi %s and open http://192.168.4.1/", s_ap);
}
