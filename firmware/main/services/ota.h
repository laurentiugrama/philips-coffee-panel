#pragma once
#include <stdbool.h>
/* Over-the-air update (docs/firmware.md "OTA"): the web settings page or tools/ota_upload.py posts firmware.bin to
   POST /ota on the web settings server (port 80), written with esp_ota_* as it arrives. */
void ota_start(void);          /* the rollback check of a new build */
void ota_http(void *server);   /* registers POST /ota and GET /version on an httpd server */
const char *ota_build(void);   /* build time, "2026-11-04 17:05" */
void ota_status(void);         /* console: build, partition, state */
void ota_fail_next_boot(void); /* console: the next new build restarts before it is confirmed, to test the rollback */
struct httpd_req;
bool ota_key_ok(struct httpd_req *req); /* Basic auth with the web password, or X-Panel-Key = OTA_PASSWORD (diag.c too) */
bool ota_busy(void);                     /* an update is being written */
void ota_seen(void);                     /* diag.c: /status answered, the build is reachable over Wi-Fi */
