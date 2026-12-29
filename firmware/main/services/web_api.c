/* Web settings and setup portal, the parts without the network: form bodies, settings JSON, request checks. */
#include "web_api.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "coffee.h"
#include "roles.h"

static int hexval(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    c = tolower(c);
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

bool form_get(const char *body, const char *key, char *out, size_t n)
{
    size_t kl = strlen(key);
    if (n) out[0] = 0;
    for (const char *p = body; p && *p;) {
        const char *end = strchr(p, '&');
        size_t len = end ? (size_t)(end - p) : strlen(p);
        if (len >= kl && !strncmp(p, key, kl) && (len == kl || p[kl] == '=')) {
            const char *v = p + kl + (len > kl), *ve = p + len;
            size_t o = 0;
            while (v < ve && o + 1 < n) {
                int c = (unsigned char)*v;
                if (c == '+') {
                    c = ' ';
                    v++;
                } else if (c == '%' && ve - v >= 3 && hexval(v[1]) >= 0 && hexval(v[2]) >= 0) {
                    c = hexval(v[1]) * 16 + hexval(v[2]);
                    v += 3;
                } else {
                    v++;
                }
                if (!c) break; /* a NUL ends the value */
                out[o++] = (char)c;
            }
            if (n) out[o] = 0;
            return true;
        }
        p = end ? end + 1 : NULL;
    }
    return false;
}

static const char *set(const char *v) { return v[0] ? "set" : "not set"; }

char *settings_json(const settings_t *s, bool locked)
{
    cJSON *o = cJSON_CreateObject();
    if (!o) return NULL;
    cJSON_AddNumberToObject(o, "bright", s->bright);
    cJSON_AddNumberToObject(o, "dim_s", s->dim_s);
    cJSON_AddNumberToObject(o, "off_s", s->off_s);
    cJSON_AddStringToObject(o, "wifi_ssid", s->wifi_ssid);
    cJSON_AddStringToObject(o, "wifi_pass", set(s->wifi_pass));
    cJSON_AddNumberToObject(o, "mode", s->mode);
    cJSON_AddStringToObject(o, "ha_url", s->ha_url);
    cJSON_AddStringToObject(o, "ha_token", set(s->ha_token));
    cJSON_AddStringToObject(o, "dev_host", s->dev_host);
    cJSON_AddStringToObject(o, "dev_key", set(s->dev_key));
    cJSON *map = cJSON_AddObjectToObject(o, "map");
    for (int r = 0; r < ER_COUNT; r++) cJSON_AddStringToObject(map, roles_default_object_id((erole_t)r), s->map[r]);
    cJSON *tiles = cJSON_AddArrayToObject(o, "tiles");
    for (int i = 0; i < 4; i++) cJSON_AddItemToArray(tiles, cJSON_CreateNumber(s->tiles[i]));
    cJSON_AddNumberToObject(o, "grease_days", s->grease_days);
    cJSON_AddNumberToObject(o, "grease_days_heavy", s->grease_days_heavy);
    cJSON_AddNumberToObject(o, "aqua_days", s->aqua_days);
    cJSON_AddNumberToObject(o, "aqua_cups", s->aqua_cups);
    cJSON_AddStringToObject(o, "tz", s->tz);
    cJSON_AddStringToObject(o, "web_pass", set(s->web_pass));
    cJSON_AddStringToObject(o, "hostname", s->hostname);
    cJSON_AddBoolToObject(o, "controls", s->controls && !locked);
    cJSON_AddBoolToObject(o, "controls_locked", locked);
    char *text = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    return text;
}

/* ---- applying a form ---- */
typedef enum { F_STR, F_SECRET, F_U8, F_U16, F_MODE, F_BOOL } ftype_t;
typedef struct {
    const char *key;
    ftype_t type;
    size_t off, size;
    long min, max;
    bool restart, setup; /* changing it needs a restart; part of the setup portal form */
    bool (*valid)(const char *v);
} field_t;

static bool v_any(const char *v) { (void)v; return true; }
static bool v_url(const char *v)
{
    return !v[0] || !strncmp(v, "http://", 7) || !strncmp(v, "https://", 8) || !strncmp(v, "ws://", 5) ||
           !strncmp(v, "wss://", 6);
}
/* a host name or IPv4 address (letters, digits, '.', '-'), optionally ":port" with a port from 1 to 65535 (default
   6053) */
static bool v_host(const char *v)
{
    const char *colon = strchr(v, ':');
    size_t hl = colon ? (size_t)(colon - v) : strlen(v);
    for (size_t i = 0; i < hl; i++)
        if (!isalnum((unsigned char)v[i]) && !strchr(".-", v[i])) return false;
    if (!colon) return true;
    const char *p = colon + 1;
    if (!hl || !*p || strlen(p) > 5) return false;
    long port = 0;
    for (; *p; p++) {
        if (!isdigit((unsigned char)*p)) return false;
        port = port * 10 + (*p - '0');
    }
    return port >= 1 && port <= 65535;
}
static bool v_hostname(const char *v) /* DHCP / mDNS name: lower-case letters, digits, '-', not first */
{
    if (!v[0] || v[0] == '-') return false;
    for (; *v; v++)
        if (!(islower((unsigned char)*v) || isdigit((unsigned char)*v) || *v == '-')) return false;
    return true;
}
static bool v_tz(const char *v) /* POSIX TZ: printable, no quotes ("<-03>3" is valid) */
{
    if (!v[0]) return false;
    for (; *v; v++)
        if (!isprint((unsigned char)*v) || strchr("\"'&\\", *v)) return false;
    return true;
}
static bool v_key(const char *v) /* base64 */
{
    for (; *v; v++)
        if (!isalnum((unsigned char)*v) && !strchr("+/=", *v)) return false;
    return true;
}
static bool v_entity(const char *v) /* entity id or object id */
{
    for (; *v; v++)
        if (!(islower((unsigned char)*v) || isdigit((unsigned char)*v) || *v == '_' || *v == '.')) return false;
    return true;
}

#define STR(k, t, r, su, va) {#k, t, offsetof(settings_t, k), sizeof(((settings_t *)0)->k), 0, 0, r, su, va}
#define NUM(k, t, lo, hi) {#k, t, offsetof(settings_t, k), sizeof(((settings_t *)0)->k), lo, hi, false, false, v_any}
static const field_t FIELDS[] = {
    NUM(bright, F_U8, 1, 100),
    NUM(dim_s, F_U16, 0, 3600),
    NUM(off_s, F_U16, 0, 36000),
    STR(wifi_ssid, F_STR, true, true, v_any),
    STR(wifi_pass, F_SECRET, true, true, v_any),
    {"mode", F_MODE, offsetof(settings_t, mode), 1, 1, 2, true, true, v_any},
    STR(ha_url, F_STR, true, true, v_url),
    STR(ha_token, F_SECRET, true, true, v_any),
    STR(dev_host, F_STR, true, true, v_host),
    STR(dev_key, F_SECRET, true, true, v_key),
    NUM(grease_days, F_U16, 1, 365),
    NUM(grease_days_heavy, F_U16, 1, 365),
    NUM(aqua_days, F_U16, 1, 365),
    NUM(aqua_cups, F_U16, 1, 5000),
    STR(tz, F_STR, false, false, v_tz),
    STR(web_pass, F_SECRET, false, true, v_any),
    STR(hostname, F_STR, true, false, v_hostname),
    {"controls", F_BOOL, offsetof(settings_t, controls), 1, 0, 1, false, false, v_any},
};
#define NFIELDS (sizeof FIELDS / sizeof FIELDS[0])

/* a pasted value with a line break (or any control character) is refused, never stored */
static bool has_control(const char *v)
{
    for (; *v; v++)
        if ((unsigned char)*v < 0x20 || *v == 0x7f) return true;
    return false;
}

static bool parse_long(const char *v, long *out)
{
    char *end;
    if (!v[0]) return false;
    long x = strtol(v, &end, 10);
    if (*end) return false;
    *out = x;
    return true;
}

/* known keys of the body when only setup fields are allowed */
static bool only_setup_keys(const char *body, char *err, size_t n)
{
    for (const char *p = body; p && *p;) {
        const char *end = strchr(p, '&');
        size_t len = strcspn(p, "=&");
        bool ok = false;
        for (size_t i = 0; i < NFIELDS && !ok; i++) {
            const field_t *f = &FIELDS[i];
            char clr[40];
            snprintf(clr, sizeof clr, "%s_clear", f->key);
            ok = f->setup && ((strlen(f->key) == len && !strncmp(p, f->key, len)) ||
                              (f->type == F_SECRET && strlen(clr) == len && !strncmp(p, clr, len)));
        }
        if (!ok) {
            snprintf(err, n, "not a setup field: %.*s", (int)(len > 24 ? 24 : len), p);
            return false;
        }
        p = end ? end + 1 : NULL;
    }
    return true;
}

#define VMAX 320 /* the longest field (ha_token, 256) and room to tell an over-long value */

static bool apply(settings_t *s, const char *body, bool locked, bool setup, bool *restart, char *err, size_t n)
{
    settings_t *t = malloc(sizeof *t);
    char *v = malloc(VMAX);
    bool ok = t && v;
    if (!ok) snprintf(err, n, "out of memory");
    bool rs = false, new_token = false, new_key = false, new_web_pass = false;
    if (ok) {
        *t = *s;
        if (setup) { /* the portal never reuses a stored secret */
            t->wifi_pass[0] = t->ha_token[0] = t->dev_key[0] = t->web_pass[0] = 0;
        }
    }
    for (size_t i = 0; ok && i < NFIELDS; i++) {
        const field_t *f = &FIELDS[i];
        if (setup && !f->setup) continue;
        uint8_t *dst = (uint8_t *)t + f->off;
        bool is_web_pass = f->off == offsetof(settings_t, web_pass);
        if (f->type == F_SECRET) {
            char clr[40];
            snprintf(clr, sizeof clr, "%s_clear", f->key);
            if (form_get(body, clr, v, 8) && !strcmp(v, "1")) {
                if (is_web_pass) {
                    ok = false;
                    snprintf(err, n, "the web settings password cannot be removed");
                    break;
                }
                if (dst[0]) rs |= f->restart;
                dst[0] = 0;
            }
        }
        if (!form_get(body, f->key, v, VMAX)) continue;
        long x = 0;
        switch (f->type) {
        case F_SECRET:
            if (!v[0]) break; /* empty: keep the stored secret */
            /* fallthrough */
        case F_STR:
            if (strlen(v) >= f->size) {
                ok = false;
                snprintf(err, n, "%s is too long (at most %u characters)", f->key, (unsigned)f->size - 1);
                break;
            }
            if (has_control(v) || !f->valid(v)) {
                ok = false;
                snprintf(err, n, "invalid value for %s", f->key);
                break;
            }
            if (f->type == F_SECRET) {
                new_token |= f->off == offsetof(settings_t, ha_token);
                new_key |= f->off == offsetof(settings_t, dev_key);
                new_web_pass |= is_web_pass && strcmp((char *)dst, v);
            }
            if (strcmp((char *)dst, v)) {
                rs |= f->restart;
                snprintf((char *)dst, f->size, "%s", v);
            }
            break;
        case F_U8:
        case F_U16:
        case F_MODE:
            if (!parse_long(v, &x) || x < f->min || x > f->max) {
                ok = false;
                snprintf(err, n, "%s must be a number from %ld to %ld", f->key, f->min, f->max);
                break;
            }
            if (f->type == F_U16) {
                uint16_t u = (uint16_t)x;
                memcpy(dst, &u, sizeof u);
            } else {
                if (*dst != (uint8_t)x) rs |= f->restart;
                *dst = (uint8_t)x;
            }
            break;
        case F_BOOL:
            t->controls = !strcmp(v, "1") || !strcmp(v, "on") || !strcmp(v, "true");
            if (locked) t->controls = false;
            break;
        }
    }
    /* map_<role default object id>, tile0..tile3 */
    for (int r = 0; ok && !setup && r < ER_COUNT; r++) {
        char key[48];
        snprintf(key, sizeof key, "map_%s", roles_default_object_id((erole_t)r));
        if (!form_get(body, key, v, VMAX)) continue;
        if (strlen(v) >= sizeof t->map[r] || !v_entity(v)) {
            ok = false;
            snprintf(err, n, "invalid or too long entity id for %s", key + 4);
        } else {
            snprintf(t->map[r], sizeof t->map[r], "%s", v);
        }
    }
    for (int i = 0; ok && !setup && i < 4; i++) {
        char key[16];
        long x;
        snprintf(key, sizeof key, "tile%d", i);
        if (!form_get(body, key, v, 8)) continue;
        if (!parse_long(v, &x) || x < -1 || x >= DR_COUNT) {
            ok = false;
            snprintf(err, n, "%s must be a drink from 0 to %d, or -1", key, DR_COUNT - 1);
        } else {
            t->tiles[i] = (int8_t)x;
        }
    }
    if (ok) {
        /* a secret never follows a changed destination */
        if (strcmp(t->ha_url, s->ha_url) && !new_token && !setup) t->ha_token[0] = 0;
        if (strcmp(t->dev_host, s->dev_host) && !new_key && !setup) t->dev_key[0] = 0;
        if (!settings_is_configured(t)) {
            ok = false;
            snprintf(err, n, !t->wifi_ssid[0] ? "the Wi-Fi name is needed"
                             : t->mode == 1   ? "Home Assistant needs its address and an access token"
                             : t->mode == 2   ? "direct mode needs the machine's address"
                                              : "choose Home Assistant or direct");
        } else if ((setup || new_web_pass) && strlen(t->web_pass) < 8) {
            ok = false;
            snprintf(err, n, "the web settings password needs at least 8 characters");
        }
    }
    if (ok) {
        *s = *t;
        if (restart) *restart = rs;
        if (n) err[0] = 0;
    }
    if (t) memset(t, 0, sizeof *t); /* secrets do not linger in freed memory */
    if (v) memset(v, 0, VMAX);
    free(t);
    free(v);
    return ok;
}

bool settings_apply_form(settings_t *s, const char *body, bool locked, bool *restart, char *err, size_t n)
{
    return apply(s, body, locked, false, restart, err, n);
}

bool settings_apply_setup(settings_t *s, const char *body, char *err, size_t n)
{
    return only_setup_keys(body, err, n) && apply(s, body, false, true, NULL, err, n);
}

bool settings_apply_wifi(settings_t *s, const char *body, char *err, size_t n)
{
    for (const char *p = body; p && *p;) { /* only the two Wi-Fi keys */
        size_t len = strcspn(p, "=&");
        if (!((len == 9 && !strncmp(p, "wifi_ssid", 9)) || (len == 9 && !strncmp(p, "wifi_pass", 9)))) {
            snprintf(err, n, "only the Wi-Fi can be changed here: %.*s", (int)(len > 24 ? 24 : len), p);
            return false;
        }
        p = strchr(p, '&');
        if (p) p++;
    }
    char ssid[sizeof s->wifi_ssid + 1], pass[sizeof s->wifi_pass + 1];
    bool ok = false;
    form_get(body, "wifi_pass", pass, sizeof pass); /* absent or empty: an open network */
    if (!form_get(body, "wifi_ssid", ssid, sizeof ssid) || !ssid[0]) snprintf(err, n, "the Wi-Fi name is needed");
    else if (strlen(ssid) >= sizeof s->wifi_ssid) snprintf(err, n, "wifi_ssid is too long (at most %u characters)", (unsigned)sizeof s->wifi_ssid - 1);
    else if (strlen(pass) >= sizeof s->wifi_pass) snprintf(err, n, "wifi_pass is too long (at most %u characters)", (unsigned)sizeof s->wifi_pass - 1);
    else if (has_control(ssid) || has_control(pass)) snprintf(err, n, "invalid value for the Wi-Fi");
    else ok = true;
    if (ok) {
        memset(s->wifi_ssid, 0, sizeof s->wifi_ssid);
        memset(s->wifi_pass, 0, sizeof s->wifi_pass);
        memcpy(s->wifi_ssid, ssid, strlen(ssid));
        memcpy(s->wifi_pass, pass, strlen(pass));
        if (n) err[0] = 0;
    }
    memset(pass, 0, sizeof pass);
    return ok;
}

int web_setup_gate(bool reopened, bool csrf_ok, const char *authorization, const char *web_pass, lockout_t *l,
                   int64_t now_ms)
{
    if (!csrf_ok) return 403;
    if (!reopened) return 0; /* the first setup: nothing stored to protect yet */
    if (lockout_blocked(l, now_ms)) return 429;
    if (!web_pass[0]) return 403; /* nothing to check the caller against */
    if (!authorization) return 401;
    if (!web_basic_ok(authorization, web_pass)) {
        lockout_fail(l, now_ms);
        return 401;
    }
    return 0;
}

/* ---- request checks ---- */
bool web_ct_equal(const char *a, const char *b, size_t max)
{
    size_t la = strnlen(a, max), lb = strnlen(b, max);
    unsigned diff = (unsigned)(la ^ lb) | (unsigned)(la >= max) | (unsigned)(lb >= max);
    for (size_t i = 0; i < max; i++) { /* every byte up to max, whatever the lengths */
        unsigned char x = i < la ? (unsigned char)a[i] : 0, y = i < lb ? (unsigned char)b[i] : 0;
        diff |= x ^ y;
    }
    return diff == 0;
}

static int b64val(int c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    return c == '+' ? 62 : c == '/' ? 63 : -1;
}

bool web_basic_ok(const char *header, const char *pass)
{
    if (!header || !pass || !pass[0] || strncmp(header, "Basic ", 6)) return false;
    char dec[128];
    size_t o = 0;
    unsigned acc = 0;
    int bits = 0;
    for (const char *p = header + 6; *p && *p != '='; p++) {
        int x = b64val((unsigned char)*p);
        if (x < 0 || o + 1 >= sizeof dec) return false;
        acc = acc << 6 | (unsigned)x;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            dec[o++] = (char)(acc >> bits & 0xff);
        }
    }
    dec[o] = 0;
    const char *got = memchr(dec, ':', o);
    bool ok = got && web_ct_equal(got + 1, pass, 64); /* web_pass holds at most 32 */
    memset(dec, 0, sizeof dec);
    return ok;
}

/* "http://<host>" exactly, or followed by '/' (Referer) */
static bool same_origin(const char *v, const char *host, bool path_ok)
{
    if (strncmp(v, "http://", 7)) return false;
    size_t hl = strlen(host);
    if (!hl || strncmp(v + 7, host, hl)) return false;
    char c = v[7 + hl];
    return c == 0 || (path_ok && c == '/');
}

bool web_csrf_ok(const char *x, const char *origin, const char *referer, const char *host)
{
    if (!x || strcmp(x, "1") || !host) return false;
    if (origin) return same_origin(origin, host, false);
    if (referer) return same_origin(referer, host, true);
    return true; /* tools (curl, ota_upload.py) send neither */
}

bool lockout_blocked(const lockout_t *l, int64_t now_ms) { return now_ms < l->until_ms; }

void lockout_fail(lockout_t *l, int64_t now_ms)
{
    l->fail_ms[l->next] = now_ms;
    l->next = (l->next + 1) % LOCKOUT_FAILS;
    int recent = 0;
    for (int i = 0; i < LOCKOUT_FAILS; i++)
        if (l->fail_ms[i] && now_ms - l->fail_ms[i] < LOCKOUT_WINDOW_MS) recent++;
    if (recent >= LOCKOUT_FAILS) {
        l->until_ms = now_ms + LOCKOUT_MS;
        memset(l->fail_ms, 0, sizeof l->fail_ms); /* a fresh count after the lock */
    }
}
