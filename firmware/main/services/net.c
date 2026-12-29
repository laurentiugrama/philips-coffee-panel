#include "net.h"
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hub.h"
#include "esp_netif_net_stack.h"
#include "lwip/acd.h"
#include "lwip/netdb.h"
#include "lwip/netif.h"
#include "lwip/sockets.h"
#include "coffee.h"
#include "mdns.h"
#include "panel_conf.h"
#include "settings.h"
#include "portal.h"
#include "esp_timer.h"
#define PROBE_MS 60000
#define PROBE_DOWN_MS 10000
static const char *TAG = "net";
/* From the settings (services/settings.c); the fixed-address keys NET_* still come from panel.conf (developers). */
#define s_ssid S.wifi_ssid
#define s_pass S.wifi_pass
#define s_url S.ha_url
#define s_token S.ha_token
#define s_name S.hostname
static esp_netif_t *s_sta;
static net_status_t s_net;

const char *net_missing(void)
{
    static char text[80];
    const char *names[4];
    int n = 0;
    if (!s_ssid[0]) {
        names[n++] = "Wi-Fi name";
    }
    if (S.mode == 0) {
        names[n++] = "connection mode";
    } else if (S.mode == 2) {
        if (!S.dev_host[0]) {
            names[n++] = "machine address";
        }
    } else {
        if (!s_url[0]) {
            names[n++] = "home address";
        }
        if (!s_token[0]) {
            names[n++] = "access token";
        }
    }
    text[0] = 0;
    for (int i = 0; i < n; i++) {
        strlcat(text, i == 0 ? "" : i == n - 1 ? " and " : ", ", sizeof(text));
        strlcat(text, names[i], sizeof(text));
    }
    return text;
}
bool net_configured(void)
{
    return settings_configured();
}
void net_wifi_init(void)
{
    static bool done;
    if (done) {
        return;
    }
    done = true;
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
}
/* NET_IP in panel.conf: the panel takes that address itself instead of asking the router (the router cannot reserve one) */
static bool fixed_address(esp_netif_t *sta)
{
    esp_netif_ip_info_t ip = {0};
    if (!PANEL_NET_IP[0] || esp_netif_str_to_ip4(PANEL_NET_IP, &ip.ip) != ESP_OK) {
        return false;
    }
    esp_netif_str_to_ip4(PANEL_NET_MASK[0] ? PANEL_NET_MASK : "255.255.255.0", &ip.netmask);
    esp_netif_str_to_ip4(PANEL_NET_GATEWAY, &ip.gw);
    esp_netif_dhcpc_stop(sta);
    esp_netif_set_ip_info(sta, &ip);
    const char *dns[2] = {PANEL_NET_DNS[0] ? PANEL_NET_DNS : PANEL_NET_GATEWAY, PANEL_NET_DNS2};
    for (int i = 0; i < 2; i++) {
        esp_netif_dns_info_t d = {.ip.type = ESP_IPADDR_TYPE_V4};
        if (dns[i][0] && esp_netif_str_to_ip4(dns[i], &d.ip.u_addr.ip4) == ESP_OK) {
            esp_netif_set_dns_info(sta, i ? ESP_NETIF_DNS_BACKUP : ESP_NETIF_DNS_MAIN, &d);
        }
    }
    ESP_LOGI(TAG, "fixed address %s", PANEL_NET_IP);
    return true;
}
/*
 * Address conflict on the fixed address (RFC 5227, lwIP acd): another device answering for NET_IP takes the replies
 * of the router and of Home Assistant, so the panel loses both while the laptop may still reach it. The panel then
 * asks the router for an address (still coffee-panel.local) until the next restart, which tries NET_IP again.
 */
static struct acd s_acd;
static bool s_acd_added;
static volatile bool s_conflict;
static TaskHandle_t s_probe_task;
static void acd_event(struct netif *netif, acd_callback_enum_t state)
{
    /* lwIP thread: only flag it, the probe task does the work */
    if (state == ACD_DECLINE || state == ACD_RESTART_CLIENT) {
        s_conflict = true;
        if (s_probe_task) {
            xTaskNotifyGive(s_probe_task);
        }
    }
}
static esp_err_t acd_begin(void *ctx)
{
    struct netif *n = esp_netif_get_netif_impl(s_sta);
    if (!n) {
        return ESP_FAIL;
    }
    if (!s_acd_added) {
        acd_add(n, &s_acd, acd_event);
        s_acd_added = true;
    }
    acd_start(n, &s_acd, *netif_ip4_addr(n));
    return ESP_OK;
}
static esp_err_t acd_end(void *ctx)
{
    struct netif *n = esp_netif_get_netif_impl(s_sta);
    if (n && s_acd_added) {
        acd_remove(n, &s_acd);
        s_acd_added = false;
    }
    return ESP_OK;
}
static void use_dhcp(void)
{
    esp_netif_tcpip_exec(acd_end, NULL);
    s_net.mode = NET_DHCP_CONFLICT;
    s_net.conflicts++;
    ESP_LOGE(TAG, "another device uses %s: asking the router for an address until the next restart", PANEL_NET_IP);
    esp_netif_dhcpc_start(s_sta);
}
static void retry_cb(void *arg)
{
    (void)arg;
    esp_wifi_connect();
}
static void on_wifi(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED) {
        s_net.wifi_since = model_now_ms();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *d = data;
        s_net.wifi_drops++;
        s_net.wifi_reason = d->reason;
        s_net.wifi_since = model_now_ms();
        s_net.wifi_up = false;
        /* while it keeps failing to join, log the first try and then one in 30 (one a minute or so) */
        if (s_net.wifi_tries++ % 30 == 0) {
            ESP_LOGW(TAG, "Wi-Fi lost (reason %d, %d dBm), retrying", d->reason, d->rssi);
        }
        if (portal_active()) {
            /* the setup portal is open: a station scanning nonstop would take the access point off its channel */
            static esp_timer_handle_t retry;
            if (!retry) {
                const esp_timer_create_args_t a = {.callback = retry_cb, .name = "wifi_retry"};
                esp_timer_create(&a, &retry);
            }
            esp_timer_stop(retry);
            esp_timer_start_once(retry, 30 * 1000000LL);
        } else {
            esp_wifi_connect();
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *e = data;
        s_net.wifi_up = true;
        s_net.wifi_tries = 0;
        wifi_ap_record_t ap = {0};
        esp_wifi_sta_get_ap_info(&ap);
        ESP_LOGI(TAG, "connected, IP " IPSTR " gateway " IPSTR ", %d dBm on channel %d, access point %02x:%02x:%02x:%02x:%02x:%02x",
                 IP2STR(&e->ip_info.ip), IP2STR(&e->ip_info.gw), ap.rssi, ap.primary, ap.bssid[0], ap.bssid[1], ap.bssid[2], ap.bssid[3],
                 ap.bssid[4], ap.bssid[5]);
        if (s_net.mode == NET_FIXED) {
            esp_netif_tcpip_exec(acd_begin, NULL);
        }
        hub_ha_net_up();
    }
}
/* 0 when something answers on ip:port, a refusal included (the host is there); otherwise the errno */
static int reach(const char *host, int port, int timeout_ms)
{
    struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM}, *res = NULL;
    char p[8];
    snprintf(p, sizeof(p), "%d", port);
    if (getaddrinfo(host, p, &hints, &res) != 0 || !res) {
        return EHOSTUNREACH;
    }
    int s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s < 0) {
        freeaddrinfo(res);
        return errno ? errno : ENFILE;
    }
    fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
    int err = 0;
    if (connect(s, res->ai_addr, res->ai_addrlen) != 0) {
        err = errno;
        if (err == EINPROGRESS) {
            fd_set w;
            FD_ZERO(&w);
            FD_SET(s, &w);
            struct timeval tv = {.tv_sec = timeout_ms / 1000, .tv_usec = (timeout_ms % 1000) * 1000};
            if (select(s + 1, NULL, &w, NULL, &tv) <= 0) {
                err = ETIMEDOUT;
            } else {
                socklen_t len = sizeof(err);
                getsockopt(s, SOL_SOCKET, SO_ERROR, &err, &len);
            }
        }
    }
    close(s);
    freeaddrinfo(res);
    return err == ECONNREFUSED ? 0 : err;
}
static void note(net_reach_t *r, const char *what, int err)
{
    bool ok = err == 0;
    if (ok != r->ok || !r->since_ms) {
        r->since_ms = model_now_ms();
        if (ok) {
            ESP_LOGI(TAG, "%s reachable", what);
        } else {
            ESP_LOGW(TAG, "%s unreachable (errno %d)", what, err);
        }
    }
    r->ok = ok;
    r->err = err;
}
/* host and port of HA_URL, "http://192.0.2.10:8123" -> "192.0.2.10", 8123 */
static void ha_host(char *host, size_t n, int *port)
{
    if (S.mode == 2) { /* direct: "host" or "host:port", the ESPHome API port 6053 by default */
        snprintf(host, n, "%s", S.dev_host);
        char *colon = strchr(host, ':');
        *port = colon ? atoi(colon + 1) : 6053;
        if (colon) *colon = 0;
        return;
    }
    const char *u = strstr(s_url, "://");
    u = u ? u + 3 : s_url;
    size_t len = strcspn(u, ":/");
    snprintf(host, n, "%.*s", (int)len, u);
    *port = u[len] == ':' ? atoi(u + len + 1) : strncmp(s_url, "https", 5) == 0 ? 443 : 80;
}
static void probe_task(void *arg)
{
    char ha[64];
    int ha_port;
    ha_host(ha, sizeof(ha), &ha_port);
    for (;;) {
        if (s_conflict) {
            s_conflict = false;
            if (s_net.mode == NET_FIXED) {
                use_dhcp();
            }
        }
        bool up = false;
        if (s_net.wifi_up) {
            /* each one apart, so the log tells a Wi-Fi or address problem (router down too) from HA or the provider */
            esp_netif_ip_info_t ip;
            char gw[16] = "";
            if (esp_netif_get_ip_info(s_sta, &ip) == ESP_OK) {
                snprintf(gw, sizeof(gw), IPSTR, IP2STR(&ip.gw));
            }
            int g = reach(gw, 80, 2000);
            note(&s_net.gateway, "router", g && reach(gw, 53, 2000) ? g : 0);
            note(&s_net.home, S.mode == 2 ? "the machine" : "Home Assistant", reach(ha, ha_port, 3000));
            up = reach("1.1.1.1", 53, 3000) == 0 || reach("8.8.8.8", 53, 3000) == 0;
            note(&s_net.internet, "internet", up ? 0 : ETIMEDOUT);
        }
        /* retried sooner while down, which also covers the first probe running before Wi-Fi is up */
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(up && s_net.home.ok ? PROBE_MS : PROBE_DOWN_MS));
    }
}
void net_status(net_status_t *st)
{
    *st = s_net;
}
void net_wifi_reconnect(void)
{
    ESP_LOGW(TAG, "joining Wi-Fi again");
    esp_wifi_disconnect(); /* the disconnect event connects again */
}
void net_start(void)
{
    setenv("TZ", S.tz, 1);
    tzset();
    net_wifi_init();
    s_sta = esp_netif_create_default_wifi_sta();
    esp_netif_set_hostname(s_sta, s_name);
    s_net.mode = fixed_address(s_sta) ? NET_FIXED : NET_DHCP;
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_wifi, NULL);
    wifi_config_t cfg = {0};
    strlcpy((char *)cfg.sta.ssid, s_ssid, sizeof(cfg.sta.ssid));
    strlcpy((char *)cfg.sta.password, s_pass, sizeof(cfg.sta.password));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &cfg));
    esp_wifi_set_ps(WIFI_PS_NONE);
    ESP_ERROR_CHECK(esp_wifi_start());
    /* <hostname>.local: the web settings, tools/ota_upload.py */
    if (mdns_init() == ESP_OK) {
        mdns_hostname_set(s_name);
        mdns_instance_name_set("Coffee panel");
    }
    esp_sntp_config_t sntp = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    esp_netif_sntp_init(&sntp);
    hub_backend_start(s_url, s_token); /* S.mode: Home Assistant, direct or none */
    xTaskCreate(probe_task, "probe", 4096, NULL, 2, &s_probe_task);
}
