/* Which machine backend runs, from the settings (S.mode): 1 Home Assistant, 2 direct (ESPHome native API), 0 none
   yet (the setup portal, Task 3). Device only; called once by net.c when Wi-Fi starts. */
#include <stdio.h>
#include "backend.h"
#include "coffee.h"
#include "direct.h"
#include "esp_log.h"
#include "hub.h"
#include "settings.h"
#include "ui.h"

static int s_mode; /* the backend started: 1 Home Assistant, 2 direct, 0 none */

/* settings_on_change: a saved change (web settings) takes effect without a restart. Runs in the saving task, after
   S was replaced under the model lock. */
static void on_settings_change(unsigned what)
{
    if (what & SET_CH_MAP) { /* a new connection finds the entities again with the new mapping */
        if (s_mode == 1) hub_ha_reconnect();
        else if (s_mode == 2) direct_reconnect();
    }
    if (what & SET_CH_TILES) {
        model_lock();
        caps_apply_tiles(S.tiles);
        model_dirty();
        model_unlock();
    }
    if (what & SET_CH_DISPLAY) ui_settings_changed(); /* brightness now; the dim and off times on the next check */
    /* SET_CH_CONTROLS: read when a drink is asked for; a CONTROLS=0 build stays locked (settings_publish) */
}

void hub_backend_start(const char *conf_url, const char *conf_token)
{
    settings_on_change = on_settings_change;
    const char *url = S.ha_url[0] ? S.ha_url : conf_url ? conf_url : "";
    const char *token = S.ha_token[0] ? S.ha_token : conf_token ? conf_token : "";
    int mode = S.mode;
    if (mode == 0 && url[0] && token[0]) {
        mode = 1; /* settings from before the mode existed: panel.conf's HA address and token */
    }
    switch (mode) {
    case 1:
        if (!url[0] || !token[0]) {
            ESP_LOGE("hub", "Home Assistant mode, but the address or the token is not set: no machine backend");
            break;
        }
        ESP_LOGI("hub", "machine backend: Home Assistant (token %s)", token[0] ? "set" : "not set");
        s_mode = 1;
        hub_ha_start(url, token);
        hub_coffee_start();
        break;
    case 2:
        ESP_LOGI("hub", "machine backend: direct (ESPHome API)");
        s_mode = 2;
        backend_select(&BACKEND_DIRECT);
        BACKEND_DIRECT.start();
        break;
    default:
        ESP_LOGW("hub", "no machine backend set up yet (mode %d)", mode);
        break;
    }
}
