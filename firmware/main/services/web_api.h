/* The pure parts of the web settings and the setup portal (host tests): form bodies in, settings JSON out,
   request checks (auth, CSRF, lock-out). */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "settings.h"

/* Value of key in an application/x-www-form-urlencoded body, decoded ('+' and %XX), truncated to n-1 bytes.
   False (out "") when the key is absent. */
bool form_get(const char *body, const char *key, char *out, size_t n);

/* The settings as JSON for the pages. Secrets (Wi-Fi password, HA token, API key, web password) are "set" or
   "not set", never their value. malloc'd, the caller frees; NULL when out of memory. */
char *settings_json(const settings_t *s, bool locked);

/* Applies the fields present in body to s, all or none: false (s untouched, err says why) when one is invalid or
   too long, or when the result would be incomplete (no Wi-Fi name, the mode's address or token missing).
   - A secret posted empty keeps its value; "<secret>_clear=1" empties it (never the web password).
   - A changed HA address (or machine address) clears the stored token (or key) unless a new one comes with it:
     a secret never follows a changed destination.
   - A new web password needs at least 8 characters.
   *restart: a field that needs a restart (Wi-Fi, mode, HA, device, hostname) changed. locked: controls stay off. */
bool settings_apply_form(settings_t *s, const char *body, bool locked, bool *restart, char *err, size_t n);

/* The setup portal's form: Wi-Fi, mode and its details, web password. It never reuses a stored secret: the Wi-Fi
   password, HA token, API key and web password start empty, so the form must bring every secret the mode needs.
   The result must be complete and the web password at least 8 characters. All or none. */
bool settings_apply_setup(settings_t *s, const char *body, char *err, size_t n);

/* The setup portal reopened on a configured panel (no Wi-Fi for 5 min): only "wifi_ssid" and "wifi_pass" are
   accepted, any other key refuses the whole form. The Wi-Fi password is the one posted (absent or empty: an open
   network); every other setting and secret stays as stored. All or none. */
bool settings_apply_wifi(settings_t *s, const char *body, char *err, size_t n);

/* Equal strings, compared over a fixed max bytes whatever their lengths (no timing hint of either). */
bool web_ct_equal(const char *a, const char *b, size_t max);

/* Basic auth: "Basic base64(user:pass)" header value against the web password. An empty password never matches. */
bool web_basic_ok(const char *header, const char *pass);

/* CSRF: a state-changing request carries "X-Coffee-Panel: 1" (a header a cross-site form cannot set), and its
   Origin, or else its Referer, when present, is http://<host>. NULL = header absent. */
bool web_csrf_ok(const char *x_coffee_panel, const char *origin, const char *referer, const char *host);

/* Lock-out after repeated wrong passwords: 5 failures within 60 s lock for 30 s (answered 429, not checked). */
#define LOCKOUT_FAILS 5
#define LOCKOUT_WINDOW_MS 60000
#define LOCKOUT_MS 30000
typedef struct {
    int64_t fail_ms[LOCKOUT_FAILS]; /* ring of the latest failures */
    int next;
    int64_t until_ms;
} lockout_t;
bool lockout_blocked(const lockout_t *l, int64_t now_ms);
void lockout_fail(lockout_t *l, int64_t now_ms);

/* POST /api/setup: 0 when it may go on, else the HTTP status to answer. The first setup (not reopened) needs only
   the CSRF rule. A reopened portal also needs the current web password as Basic auth ("authorization" header, NULL
   = absent): 401 without or with a wrong one (counted by the lock-out), 429 while locked, 403 when the panel has no
   web password to check against (a factory reset sets one). */
int web_setup_gate(bool reopened, bool csrf_ok, const char *authorization, const char *web_pass, lockout_t *l,
                   int64_t now_ms);
