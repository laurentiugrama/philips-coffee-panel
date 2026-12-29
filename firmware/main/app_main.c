#include <stdlib.h>
#include <time.h>
#include "bsp_display.h"
#include "coffee.h"
#include "console.h"
#include "diag.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "net.h"
#include "nvs_flash.h"
#include "ota.h"
#include "portal.h"
#include "settings.h"
#include "ui.h"
#include "web.h"
void app_main(void)
{
    diag_log_start();
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ESP_ERROR_CHECK(nvs_flash_init());
    }
    settings_load();
    setenv("TZ", S.tz, 1);
    tzset();
    model_init();
    lv_display_t *disp = bsp_display_start();
    /* not set up yet (first boot, factory reset): the setup portal, with demo data on the screen meanwhile */
    bool configured = net_configured();
    if (configured) {
        net_start();
    } else {
        ESP_LOGW("main", "settings are missing the %s: starting the setup portal", net_missing());
        mock_start(); /* demo data, and the console's "demo <name>" scenarios */
        portal_start();
    }
    lvgl_port_lock(0);
    ui_start(disp);
    lvgl_port_unlock();
    if (configured) {
        ota_start();
        web_auto();
        portal_watch(); /* no Wi-Fi for 5 min: the setup portal opens */
        diag_start();
    }
    console_start(disp);
}
