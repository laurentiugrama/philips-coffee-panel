#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "roles.h"
/* Panel settings, kept in NVS as this struct as is (settings_pack). Append only, never resize or move a field: an
   older, shorter blob then keeps the newer defaults. A field that must change size (e.g. map[] for a new role) needs a
   new SETTINGS_VERSION and a migration in settings_unpack; settings.c fails the build until the layout checks there
   are updated. */
typedef struct {
    uint8_t bright;
    bool controls; /* false: the panel shows the machine's data but sends it no command (chart fetches still go out) */
    uint16_t dim_s, off_s;           /* display dim / off after that many idle seconds, 0 = never */
    char wifi_ssid[33], wifi_pass[65];
    uint8_t mode;                    /* 0 unset (setup portal), 1 Home Assistant, 2 direct (ESPHome API) */
    char ha_url[160], ha_token[256];
    char dev_host[64], dev_key[48];  /* direct mode: machine host/IP and API encryption key (base64), empty = none */
    char map[ER_COUNT][64];          /* per role: entity id (HA) or object id (direct); empty = default */
    int8_t tiles[4];                 /* Home tiles as drink ids, -1 = default */
    uint16_t grease_days, grease_days_heavy, aqua_days, aqua_cups;
    char tz[48], web_pass[33], hostname[32]; /* tz: POSIX TZ string; hostname: DHCP and mDNS name, <hostname>.local */
} settings_t;
extern settings_t S;
void settings_load(void);        /* NVS blob (or the older raw blob), then panel.conf seeds on the first boot */
void settings_save(void);
void settings_reset(void);       /* factory defaults, saved: the next boot opens the setup portal */
bool settings_configured(void);  /* false: run the setup portal */
/* panel.conf CONTROLS=0: controls forced off whatever is stored or set */
bool settings_controls_locked(void);
void settings_set_controls(bool on);  /* the way to change S.controls: stays false while locked */
/* The UI refuses machine commands: controls off or locked, except in demo mode, which sends nothing to the machine
   and works in every build (CONTROLS=0 too). */
static inline bool settings_commands_off(void) { return !model_demo() && (!S.controls || settings_controls_locked()); }
/* S from a stored blob: a shorter (older) blob keeps the defaults of the newer fields; a longer one is ignored
   (false). The lock applies in every case. */
bool settings_apply_blob(settings_t *s, const void *blob, size_t n);

/* Changes to S after boot (web settings, console): settings_publish copies a new version into S under model_lock,
   then calls settings_on_change with what changed. The hub sets the hook; NULL (default): map and tiles changes
   need a restart. */
enum { SET_CH_MAP = 1, SET_CH_TILES = 2, SET_CH_DISPLAY = 4, SET_CH_CONTROLS = 8 };
extern void (*settings_on_change)(unsigned what);
unsigned settings_publish(const settings_t *t);          /* returns the SET_CH_* bits */
unsigned settings_diff(const settings_t *a, const settings_t *b);

/* ---- pure parts (host tests) ---- */
#define SETTINGS_MAGIC 0x31535043u /* "CPS1" */
#define SETTINGS_VERSION 1 /* the layout of settings_t; a blob of another version is not read as this one */
typedef struct {
    uint32_t magic;
    uint16_t version, len; /* len: bytes of settings_t that follow (older builds wrote fewer) */
    uint32_t crc;          /* CRC-32 of those bytes */
} settings_hdr_t;
#define SETTINGS_BLOB_MAX (sizeof(settings_hdr_t) + sizeof(settings_t))
void settings_defaults(settings_t *s);     /* factory values; hostname "" (the device adds the MAC suffix) */
bool settings_is_configured(const settings_t *s);
uint32_t settings_crc32(const void *data, size_t n);
size_t settings_pack(const settings_t *s, uint8_t *out, size_t n); /* header + struct; 0 when out is too small */
bool settings_unpack(settings_t *s, const uint8_t *blob, size_t n); /* false (s untouched) on a bad magic, length or CRC */
/* Build-time pre-seed (panel.conf). NULL or "" members seed nothing. */
typedef struct {
    const char *wifi_ssid, *wifi_pass, *ha_url, *ha_token, *dev_host, *dev_key, *tz, *web_pass, *hostname;
} settings_seed_t;
/* Fills only the empty fields of s; mode 0 becomes 1 with an HA URL and token, 2 with a device host. True if any
   field changed. */
bool settings_seed(settings_t *s, const settings_seed_t *seed);
/* "coffee-panel-xxxx" from the last 2 MAC bytes */
void settings_default_hostname(char *buf, size_t n, const uint8_t mac[6]);
bool settings_seed_conf(settings_t *s); /* device: settings_seed with the panel.conf values of this build */
