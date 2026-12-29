#include "ota.h"
#include <stdio.h>
#include <string.h>
#include "esp_app_desc.h"
#include "esp_app_format.h"
#include "esp_attr.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hub.h"
#include "panel_build.h"
#include "diag.h"
#include "panel_conf.h"
#include "net.h"
#include "settings.h"
#include "ui.h"
#include "web.h"
#define CHUNK (64 * 1024) /* one flash block: esp_ota_write erases what it writes, and a whole block erases much faster than 16 sectors */
#define CONFIRM_S 90 /* a new build has this long to reach Home Assistant (or, failing that, to answer over Wi-Fi), otherwise the previous one comes back */
#define FAIL_MAGIC 0x0FA11ED0u
static const char *TAG = "ota";
/* set by the console "ota fail", survives the restart into the new build */
static RTC_NOINIT_ATTR uint32_t s_fail_next;
static volatile bool s_busy; /* an update is being written: diag.c does not restart the panel meanwhile */
static volatile bool s_seen; /* /version or /status answered since boot: this build can be reached over Wi-Fi */

const char *ota_build(void)
{
    return PANEL_BUILD;
}
static void show(int pct)
{
    lvgl_port_lock(0);
    ui_updating(pct);
    lvgl_port_unlock();
}
bool ota_key_ok(httpd_req_t *req)
{
    return web_auth(req) == WA_OK; /* lock-out, CSRF for POST, web password or X-Panel-Key (web.c) */
}
static esp_err_t reply(httpd_req_t *req, const char *status, const char *text)
{
    httpd_resp_set_status(req, status);
    return httpd_resp_sendstr(req, text);
}
/* fills buf with n bytes, or what is left of the upload; 0 when the connection broke */
static int recv_full(httpd_req_t *req, char *buf, int n)
{
    int got = 0, timeouts = 0;
    while (got < n) {
        int r = httpd_req_recv(req, buf + got, n - got);
        if (r == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 3) {
            continue;
        }
        if (r <= 0) {
            return 0;
        }
        got += r;
    }
    return got;
}
static esp_err_t get_version(httpd_req_t *req)
{
    char sha[17], text[200]; /* the first 9 hex digits (CONFIG_APP_RETRIEVE_LEN_ELF_SHA) */
    esp_app_get_elf_sha256(sha, sizeof(sha));
    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_ota_img_states_t st;
    bool pending = esp_ota_get_state_partition(run, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY;
    wifi_ap_record_t ap = {0};
    esp_wifi_sta_get_ap_info(&ap);
    hub_ha_status_t ha;
    hub_ha_status(&ha);
    bool home = ha.connected;
    s_seen = true;
    /* the build for anyone (tools/ota_upload.py finds the panel with it); the Wi-Fi details only with the password */
    bool full = web_auth(req) == WA_OK;
    int k = snprintf(text, sizeof(text), "{\"build\":\"%s\",\"sha\":\"%s\",\"partition\":\"%s\",\"confirmed\":%s,\"home\":%s",
                     PANEL_BUILD, sha, run->label, pending ? "false" : "true", home ? "true" : "false");
    if (full && k > 0 && k < (int)sizeof(text)) {
        k += snprintf(text + k, sizeof(text) - k, ",\"rssi\":%d,\"channel\":%d", ap.rssi, ap.primary);
    }
    if (k > 0 && k < (int)sizeof(text)) {
        snprintf(text + k, sizeof(text) - k, "}\n");
    }
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, text);
}
static esp_err_t post_ota(httpd_req_t *req)
{
    if (!ota_key_ok(req)) {
        ESP_LOGW(TAG, "update refused");
        return web_deny(req);
    }
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    size_t total = req->content_len;
    if (!part || total < 4096 || total > part->size) {
        return reply(req, "400 Bad Request", "no image, or too large for the slot\n");
    }
    char *buf = malloc(CHUNK);
    if (!buf) {
        return reply(req, "500 Internal Server Error", "out of memory\n");
    }
    ESP_LOGI(TAG, "receiving %u bytes into %s", (unsigned)total, part->label);
    s_busy = true;
    esp_ota_handle_t h = 0;
    const char *why = NULL;
    size_t done = 0;
    int shown = -1;
    int64_t t_net = 0, t_flash = 0, t0 = esp_timer_get_time();
    while (!why && done < total) {
        int64_t a = esp_timer_get_time();
        int n = recv_full(req, buf, total - done < CHUNK ? total - done : CHUNK);
        t_net += esp_timer_get_time() - a;
        if (n == 0) {
            why = "upload interrupted";
            break;
        }
        if (done == 0) {
            /* the first chunk holds the app description: only a coffee panel build goes in */
            const esp_app_desc_t *d = (const esp_app_desc_t *)(buf + sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t));
            if (d->magic_word != ESP_APP_DESC_MAGIC_WORD || strncmp(d->project_name, esp_app_get_description()->project_name, sizeof(d->project_name))) {
                why = "not a coffee panel build";
                break;
            }
            /* erased as the image arrives, a block per write: erasing 2 MB up front froze the UI for 4.5 s, and 4 KB
               writes erased sector by sector (flash 18 s for 2 MB; measured 2026-11-04) */
            show(0);
            shown = 0;
            int64_t e = esp_timer_get_time();
            if (esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &h) != ESP_OK) {
                why = "cannot open the update slot";
                break;
            }
            t_flash += esp_timer_get_time() - e;
        }
        int64_t w = esp_timer_get_time();
        esp_err_t werr = esp_ota_write(h, buf, n);
        t_flash += esp_timer_get_time() - w;
        if (werr != ESP_OK) {
            why = "flash write failed";
            break;
        }
        done += n;
        int pct = done * 100 / total;
        if (pct != shown) {
            shown = pct;
            show(pct);
        }
    }
    free(buf);
    s_busy = false;
    if (why && h) {
        esp_ota_abort(h);
    } else if (!why) {
        esp_err_t err = esp_ota_end(h);
        if (err != ESP_OK) {
            why = err == ESP_ERR_OTA_VALIDATE_FAILED ? "image check failed" : "cannot close the update slot";
        } else if (esp_ota_set_boot_partition(part) != ESP_OK) {
            why = "cannot switch to the new build";
        }
    }
    if (why) {
        ESP_LOGE(TAG, "update failed after %u bytes: %s", (unsigned)done, why);
        if (shown >= 0) {
            show(-1);
        }
        char text[80];
        snprintf(text, sizeof(text), "%s\n", why);
        return reply(req, "500 Internal Server Error", text);
    }
    ESP_LOGI(TAG, "update written to %s in %d ms (network %d, flash %d), restarting", part->label, (int)((esp_timer_get_time() - t0) / 1000),
             (int)(t_net / 1000), (int)(t_flash / 1000));
    reply(req, "200 OK", "ok, restarting\n");
    vTaskDelay(pdMS_TO_TICKS(200));
    diag_restart("update");
    return ESP_OK;
}
static void confirm_task(void *fail)
{
    if (fail) {
        ESP_LOGW(TAG, "test: restarting before the new build is confirmed");
        vTaskDelay(pdMS_TO_TICKS(5000));
        diag_restart("rollback test");
    }
    for (int s = 1; s <= CONFIRM_S; s++) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        hub_ha_status_t ha;
        hub_ha_status(&ha);
        bool hub = ha.connected;
        /* the UI task answering too, not only the network */
        bool ui = lvgl_port_lock(2000);
        if (ui) {
            lvgl_port_unlock();
        }
        /* without HA at the end (or in direct mode), kept if it answered over Wi-Fi or is on the Wi-Fi: it can take
           the next update, and a fault of the network or of HA must not reject a good build */
        net_status_t net;
        net_status(&net);
        if (ui && (hub || (s == CONFIRM_S && (s_seen || net.wifi_up)))) {
            esp_ota_mark_app_valid_cancel_rollback();
            if (hub) {
                ESP_LOGI(TAG, "new build %s confirmed after %d s", PANEL_BUILD, s);
            } else {
                ESP_LOGW(TAG, "new build %s kept without Home Assistant (it is on the Wi-Fi)", PANEL_BUILD);
            }
            vTaskDelete(NULL);
        }
    }
    ESP_LOGE(TAG, "new build not confirmed in %d s, going back to the previous one", CONFIRM_S);
    diag_restart_why("new build not confirmed, back to the previous one");
    esp_ota_mark_app_invalid_rollback_and_reboot();
    vTaskDelete(NULL);
}
void ota_start(void)
{
    bool fail = s_fail_next == FAIL_MAGIC;
    s_fail_next = 0;
    esp_ota_img_states_t st;
    if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY) {
        ESP_LOGI(TAG, "new build %s: waiting for Home Assistant to confirm it", PANEL_BUILD);
        xTaskCreate(confirm_task, "ota_ok", 3072, fail ? (void *)1 : NULL, 2, NULL);
    }
}
/* the upload and version endpoints, on the web settings server (services/web.c) */
void ota_http(void *server)
{
    const httpd_uri_t up = {.uri = "/ota", .method = HTTP_POST, .handler = post_ota};
    const httpd_uri_t ver = {.uri = "/version", .method = HTTP_GET, .handler = get_version};
    httpd_register_uri_handler((httpd_handle_t)server, &up);
    httpd_register_uri_handler((httpd_handle_t)server, &ver);
}
void ota_status(void)
{
    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_ota_img_states_t st;
    const char *state = "flashed over USB";
    if (esp_ota_get_state_partition(run, &st) == ESP_OK) {
        state = st == ESP_OTA_IMG_PENDING_VERIFY ? "waiting for confirmation" : st == ESP_OTA_IMG_VALID ? "confirmed" : "flashed over USB";
    }
    char sha[17];
    esp_app_get_elf_sha256(sha, sizeof(sha));
    printf("build %s, sha %s, %s, %s\n", PANEL_BUILD, sha, run->label, state);
}
bool ota_busy(void)
{
    return s_busy;
}
void ota_seen(void)
{
    s_seen = true;
}
void ota_fail_next_boot(void)
{
    s_fail_next = FAIL_MAGIC;
}
