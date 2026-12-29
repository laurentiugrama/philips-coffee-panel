/* Web settings server on the LAN (Task 3): http://<hostname>.local/, HTTP Basic with the web password. */
#pragma once
#include <stdbool.h>
#include "esp_http_server.h"
void web_open(int minutes);   /* start on demand for that many minutes (0 = until restart) */
bool web_running(void);
const char *web_url(void);    /* "http://<hostname>.local/", "" before the network is up */
/* After net_start: starts the server, and keeps it only if free internal RAM stays >= 24 KB with it on and the link
   up (design 10); otherwise the server runs on demand (web_open). */
void web_auto(void);
bool web_on_demand(void);     /* the RAM rule chose on-demand */
void web_start_portal(void);  /* the setup portal's pages instead of the settings (services/portal.c) */
void web_console(const char *a, const char *b); /* console "web [open <min>|close]" */
void web_cfg_console(const char *a, const char *b); /* console "cfg ..." (services/console.c) */
/* Auth of every protected request (web.c, ota.c, diag.c): lock-out, CSRF for POST, then the web password (Basic) or
   X-Panel-Key = panel.conf OTA_PASSWORD. web_deny answers the last refusal (429, 403 or 401). */
typedef enum { WA_OK, WA_DENIED, WA_CSRF, WA_LOCKED, WA_NO_PASSWORD } web_auth_t;
web_auth_t web_auth(httpd_req_t *req);
esp_err_t web_deny(httpd_req_t *req);
bool web_csrf_req(httpd_req_t *req); /* X-Coffee-Panel: 1 and a same-host Origin/Referer */
void web_stop_portal(void);          /* back to the settings pages (the reopened portal closes) */
