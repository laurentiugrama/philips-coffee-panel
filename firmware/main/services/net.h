#pragma once
#include <stdbool.h>
#include <stdint.h>
/* Wi-Fi, time and the machine connection, from the settings (services/settings.h). */
bool net_configured(void);     /* settings_configured() */
void net_wifi_init(void);       /* netif, event loop and Wi-Fi driver, once (net_start, the setup portal) */
const char *net_missing(void); /* "" when complete, otherwise e.g. "Wi-Fi name and access token" */
void net_start(void);           /* station mode, SNTP, reachability probe, HA adapter */

typedef enum { NET_DHCP, NET_FIXED, NET_DHCP_CONFLICT } net_mode_t;
typedef struct {
    bool ok;
    int err;          /* errno of the last failed try, 0 when it answered */
    int64_t since_ms; /* model_now_ms() when ok last changed, 0 = not tried yet */
} net_reach_t;
typedef struct {
    bool wifi_up;
    int64_t wifi_since; /* last join or drop */
    int wifi_drops, wifi_reason, wifi_tries;
    net_mode_t mode;
    int conflicts;
    net_reach_t gateway, home, internet; /* probed apart, every 60 s (10 s while one is down) */
} net_status_t;
void net_status(net_status_t *st); /* diag.c */
void net_wifi_reconnect(void);     /* diag.c: leave and join the access point again */
