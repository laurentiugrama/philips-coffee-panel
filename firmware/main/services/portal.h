/* First-boot setup portal: SoftAP CoffeePanel-XXXX + captive DNS + setup pages (Task 3). */
#pragma once
#include <stdbool.h>
#include <stddef.h>
typedef enum { PORTAL_OFF, PORTAL_WAITING, PORTAL_CLIENT, PORTAL_SAVING } portal_step_t;
bool portal_active(void);
const char *portal_ap_name(void);   /* "CoffeePanel-XXXX" */
portal_step_t portal_step(void);
/* Setup mode (!settings_configured()): access point, DNS catch-all, the setup pages on http://192.168.4.1/.
   With a Wi-Fi name already set (e.g. seeded from panel.conf) it also joins that network, so the pages answer there too. */
void portal_start(void);
/* The setup form (url-encoded): checked, saved, restart in 1.5 s. False with err set when incomplete or invalid. */
/* Configured panel: after 5 min without Wi-Fi the portal opens (AP + STA, the station keeps retrying) and closes
   when the station joins again. Call once after net_start. */
void portal_watch(void);
/* Reopened (portal_reopened): only the Wi-Fi changes (settings_apply_wifi), every other setting and secret is kept;
   web.c asks for the current web password first. */
bool portal_apply(const char *body, char *err, size_t n);
bool portal_reopened(void);         /* opened by portal_watch on a configured panel */
char *portal_scan_json(void);       /* [{"ssid":..,"rssi":..,"lock":bool}], cJSON_free */
