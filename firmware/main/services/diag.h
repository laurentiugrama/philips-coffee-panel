#pragma once
/* Diagnosis without USB (docs/firmware.md "Diagnosis over Wi-Fi"): the recent log, a status report and self-repair
   when Home Assistant stays unreachable. Read with GET /status (web password). */
void diag_log_start(void);          /* first thing in app_main: keeps a copy of every log line in PSRAM */
void diag_start(void);              /* self-repair task (configured panels only) */
void diag_http(void *server);       /* ota.c: GET /status, GET /log and POST /restart on the update server */
void diag_restart(const char *why); /* restart now, and say why in the next boot's status */
void diag_restart_why(const char *why); /* for a restart done elsewhere (rollback) */
void diag_status_print(void);       /* console "diag" */
