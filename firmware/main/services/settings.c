#include "settings.h"
#include <stddef.h>
#include "coffee.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include "esp_attr.h"
#include "esp_mac.h"
#include "nvs.h"
#include "panel_conf.h"
#include "sdkconfig.h"
#include "store.h"
#else
#define CONFIG_PANEL_BACKLIGHT_DEFAULT 200 /* host tests */
#endif
/* Machine controls on by default. panel.conf CONTROLS=0 (tools/panel_conf.py) builds a read-only panel: a lock, not a
   default. The stored value and every setter are overruled, so nothing can turn the controls on in that build. */
#ifndef PANEL_CONTROLS_DEFAULT
#define PANEL_CONTROLS_DEFAULT 1
#endif
#define NS "panel"
#define KEY "cfg"           /* header + settings_t, SETTINGS_MAGIC */
#define KEY_LEGACY "settings" /* raw settings_t of the builds before the header: only bright and controls were used */

/* Factory values. The maintenance intervals are those of model/maint.c (design 7.5). */
#define SETTINGS_INIT { \
    .bright = CONFIG_PANEL_BACKLIGHT_DEFAULT,  \
    .controls = PANEL_CONTROLS_DEFAULT,  \
    .dim_s = 120, /* design §6: dim after 2 min without touch, off after 10 min */ \
    .off_s = 600,  \
    .tiles = {-1, -1, -1, -1},  \
    .grease_days = 60,  \
    .grease_days_heavy = 30,  \
    .aqua_days = 90,  \
    .aqua_cups = 600,  \
    .tz = "UTC0",  \
}
static const settings_t DEFAULTS = SETTINGS_INIT;
#ifdef ESP_PLATFORM
/* ~1.5 KB: kept out of internal RAM (CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY); settings_load fills it */
EXT_RAM_BSS_ATTR settings_t S;
#else
settings_t S = SETTINGS_INIT;
#endif
static bool s_locked = PANEL_CONTROLS_DEFAULT == 0;
void (*settings_on_change)(unsigned what);

/* every string of s ends inside its array, whatever a stored blob held */
static void terminate(settings_t *s)
{
#define T(f) s->f[sizeof s->f - 1] = 0
    T(wifi_ssid); T(wifi_pass); T(ha_url); T(ha_token); T(dev_host); T(dev_key); T(tz); T(web_pass); T(hostname);
#undef T
    for (int r = 0; r < ER_COUNT; r++) s->map[r][sizeof s->map[r] - 1] = 0;
}

bool settings_controls_locked(void) { return s_locked; }

void settings_set_controls(bool on) { S.controls = on && !s_locked; }

/* The layout of SETTINGS_VERSION 1: a resized or moved field would make every stored blob read wrong (the web
   password, the controls). Appending a field changes none of these. */
_Static_assert(SETTINGS_VERSION == 1 && ER_COUNT == 11 && offsetof(settings_t, controls) == 1 &&
                   offsetof(settings_t, map) == 633 && offsetof(settings_t, tiles) == 1337 &&
                   offsetof(settings_t, tz) == 1350 && offsetof(settings_t, web_pass) == 1398 &&
                   offsetof(settings_t, hostname) == 1431,
               "settings_t layout changed: append only, or bump SETTINGS_VERSION and migrate in settings_unpack");

bool settings_apply_blob(settings_t *s, const void *blob, size_t n)
{
    bool ok = blob && n <= sizeof *s; /* a longer blob is from a newer build: keep the defaults */
    if (ok) {
        memcpy(s, blob, n); /* a shorter blob from an older build keeps the defaults of the fields added since */
        if (n > offsetof(settings_t, controls)) {
            uint8_t raw; /* a stored byte other than 0/1 must not land in a bool as is */
            memcpy(&raw, (const uint8_t *)blob + offsetof(settings_t, controls), 1);
            s->controls = raw != 0;
        }
        terminate(s);
    }
    if (s_locked) s->controls = false;
    return ok;
}

void settings_defaults(settings_t *s)
{
    *s = DEFAULTS;
    if (s_locked) s->controls = false;
}

bool settings_is_configured(const settings_t *s)
{
    if (!s->wifi_ssid[0]) return false;
    if (s->mode == 1) return s->ha_url[0] && s->ha_token[0];
    if (s->mode == 2) return s->dev_host[0] != 0;
    return false;
}

bool settings_configured(void) { return settings_is_configured(&S); }

unsigned settings_diff(const settings_t *a, const settings_t *b)
{
    unsigned w = 0;
    if (memcmp(a->map, b->map, sizeof a->map)) w |= SET_CH_MAP;
    if (memcmp(a->tiles, b->tiles, sizeof a->tiles)) w |= SET_CH_TILES;
    if (a->bright != b->bright || a->dim_s != b->dim_s || a->off_s != b->off_s) w |= SET_CH_DISPLAY;
    if (a->controls != b->controls) w |= SET_CH_CONTROLS;
    return w;
}

unsigned settings_publish(const settings_t *t)
{
    model_lock(); /* readers (UI, hub, maint) see the old or the new settings, never half of each */
    unsigned w = settings_diff(&S, t);
    S = *t;
    if (s_locked) S.controls = false;
    model_unlock();
    if (w && settings_on_change) settings_on_change(w);
    return w;
}

uint32_t settings_crc32(const void *data, size_t n)
{
    const uint8_t *p = data;
    uint32_t c = 0xFFFFFFFFu;
    while (n--) {
        c ^= *p++;
        for (int k = 0; k < 8; k++) c = c & 1 ? (c >> 1) ^ 0xEDB88320u : c >> 1;
    }
    return ~c;
}

size_t settings_pack(const settings_t *s, uint8_t *out, size_t n)
{
    if (n < SETTINGS_BLOB_MAX) return 0;
    settings_hdr_t h = {.magic = SETTINGS_MAGIC, .version = SETTINGS_VERSION, .len = sizeof *s,
                        .crc = settings_crc32(s, sizeof *s)};
    memcpy(out, &h, sizeof h);
    memcpy(out + sizeof h, s, sizeof *s);
    return SETTINGS_BLOB_MAX;
}

bool settings_unpack(settings_t *s, const uint8_t *blob, size_t n)
{
    settings_hdr_t h;
    if (!blob || n < sizeof h) return false;
    memcpy(&h, blob, sizeof h);
    /* another version is another layout: never read as this one (a future version migrates its predecessors here) */
    if (h.magic != SETTINGS_MAGIC || h.version != SETTINGS_VERSION || n != sizeof h + h.len) return false;
    if (settings_crc32(blob + sizeof h, h.len) != h.crc) return false; /* damaged: the caller keeps the defaults */
    return settings_apply_blob(s, blob + sizeof h, h.len);
}

static bool fill(char *dst, size_t n, const char *src)
{
    if (dst[0] || !src || !src[0]) return false;
    snprintf(dst, n, "%s", src);
    return true;
}

bool settings_seed(settings_t *s, const settings_seed_t *d)
{
    bool ch = false;
    ch |= fill(s->wifi_ssid, sizeof s->wifi_ssid, d->wifi_ssid);
    ch |= fill(s->wifi_pass, sizeof s->wifi_pass, d->wifi_pass);
    ch |= fill(s->ha_url, sizeof s->ha_url, d->ha_url);
    ch |= fill(s->ha_token, sizeof s->ha_token, d->ha_token);
    ch |= fill(s->dev_host, sizeof s->dev_host, d->dev_host);
    ch |= fill(s->dev_key, sizeof s->dev_key, d->dev_key);
    ch |= fill(s->web_pass, sizeof s->web_pass, d->web_pass);
    ch |= fill(s->hostname, sizeof s->hostname, d->hostname);
    /* tz is never empty (default "UTC0"): panel.conf replaces the default only */
    if (d->tz && d->tz[0] && !strcmp(s->tz, DEFAULTS.tz) && strcmp(d->tz, s->tz)) {
        snprintf(s->tz, sizeof s->tz, "%s", d->tz);
        ch = true;
    }
    if (s->mode == 0) {
        if (s->ha_url[0] && s->ha_token[0]) s->mode = 1;
        else if (s->dev_host[0]) s->mode = 2;
        ch |= s->mode != 0;
    }
    return ch;
}

void settings_default_hostname(char *buf, size_t n, const uint8_t mac[6])
{
    snprintf(buf, n, "coffee-panel-%02x%02x", mac[4], mac[5]);
}

#ifdef ESP_PLATFORM
#ifndef PANEL_TZ /* panel_conf.h of an older tools/panel_conf.py */
#define PANEL_TZ ""
#endif
#ifndef PANEL_WEB_PASSWORD
#define PANEL_WEB_PASSWORD ""
#endif
#ifndef PANEL_DEV_HOST
#define PANEL_DEV_HOST ""
#endif
#ifndef PANEL_DEV_KEY
#define PANEL_DEV_KEY ""
#endif
static const char *set(const char *v) { return v[0] ? "set" : "not set"; }

static void own_hostname(settings_t *s)
{
    if (s->hostname[0]) return;
    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    settings_default_hostname(s->hostname, sizeof s->hostname, mac);
}

bool settings_seed_conf(settings_t *s)
{
    const settings_seed_t seed = {
        .wifi_ssid = PANEL_WIFI_SSID, .wifi_pass = PANEL_WIFI_PASSWORD, .ha_url = PANEL_HA_URL, .ha_token = PANEL_HA_TOKEN,
        .dev_host = PANEL_DEV_HOST, .dev_key = PANEL_DEV_KEY, .tz = PANEL_TZ,
        /* a developer build without WEB_PASSWORD keeps using its OTA password for the web settings */
        .web_pass = PANEL_WEB_PASSWORD[0] ? PANEL_WEB_PASSWORD : PANEL_OTA_PASSWORD, .hostname = PANEL_NET_HOSTNAME,
    };
    return settings_seed(s, &seed);
}

void settings_load(void)
{
    settings_defaults(&S);
    bool found = false;
    nvs_handle_t h;
    uint8_t *blob = malloc(SETTINGS_BLOB_MAX);
    if (blob && nvs_open(NS, NVS_READONLY, &h) == ESP_OK) {
        size_t n = SETTINGS_BLOB_MAX;
        esp_err_t err = nvs_get_blob(h, KEY, blob, &n);
        if (err == ESP_OK) {
            found = settings_unpack(&S, blob, n);
            if (!found) {
                printf("settings: stored settings damaged, using the defaults\n");
                settings_defaults(&S);
            }
        } else if (err == ESP_ERR_NVS_NOT_FOUND) {
            n = sizeof(settings_t); /* an older, shorter blob comes back with its own length */
            settings_t *old = calloc(1, sizeof *old);
            if (old && nvs_get_blob(h, KEY_LEGACY, blob, &n) == ESP_OK && settings_apply_blob(old, blob, n)) {
                S.bright = old->bright;
                S.controls = old->controls;
            }
            free(old);
        }
        nvs_close(h);
    }
    free(blob);
    /* panel.conf pre-seeds on the first boot of this format only: after a factory reset the portal opens */
    bool seeded = !found && settings_seed_conf(&S);
    own_hostname(&S);
    if (s_locked) S.controls = false;
    if (!found) settings_save();
    printf("settings: %s%s, mode %s, Wi-Fi %s (password %s), HA URL %s, HA token %s, device %s (key %s), web password %s\n",
           found ? "stored" : "new", seeded ? " (seeded from panel.conf)" : "",
           S.mode == 1 ? "Home Assistant" : S.mode == 2 ? "direct" : "unset", set(S.wifi_ssid), set(S.wifi_pass),
           set(S.ha_url), set(S.ha_token), set(S.dev_host), set(S.dev_key), set(S.web_pass));
    printf("settings: machine controls %s\n", s_locked ? "off (locked by panel.conf CONTROLS=0)" : S.controls ? "on" : "off");
}

void settings_save(void)
{
    nvs_handle_t h;
    if (s_locked) S.controls = false;
    uint8_t *blob = malloc(SETTINGS_BLOB_MAX);
    if (!blob) {
        printf("settings: out of memory, not saved\n");
        return;
    }
    size_t n = settings_pack(&S, blob, SETTINGS_BLOB_MAX);
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_blob(h, KEY, blob, n); /* NVS keeps the old blob until the new one is complete */
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    }
    free(blob);
    if (err != ESP_OK) printf("settings: save failed (%s)\n", esp_err_to_name(err));
}

void settings_reset(void)
{
    settings_defaults(&S);
    own_hostname(&S);
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_key(h, KEY_LEGACY);
        nvs_commit(h);
        nvs_close(h);
    }
    settings_save();
    store_erase(); /* the local counts, history and maintenance dates go too (docs/direct-mode.md) */
    printf("settings: factory reset\n");
}
#else
void settings_test_lock(bool locked) { s_locked = locked; }
#endif
