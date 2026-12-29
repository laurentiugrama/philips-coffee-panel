/* Host tests of the web settings and setup portal pure parts (services/web_api.c, services/settings.c). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "settings.h"
#include "web_api.h"

static int fails, checks;
#define CHECK(c)                                                                 \
    do {                                                                         \
        checks++;                                                                \
        if (!(c)) {                                                              \
            fails++;                                                             \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c); \
        }                                                                        \
    } while (0)

#define TOKEN "eyJhbGciOiJIUzI1NiJ9.SECRETTOKENBODY.sig"
static void configured(settings_t *s)
{
    settings_defaults(s);
    s->mode = 1;
    strcpy(s->wifi_ssid, "Home");
    strcpy(s->wifi_pass, "wifipass-123");
    strcpy(s->ha_url, "http://ha.local:8123");
    strcpy(s->ha_token, TOKEN);
    strcpy(s->web_pass, "webpass-456");
}
static void test_web_redact(void)
{
    settings_t s;
    settings_defaults(&s);
    s.mode = 1;
    strcpy(s.wifi_ssid, "Home");
    strcpy(s.wifi_pass, "wifipass-123");
    strcpy(s.ha_url, "http://ha.local:8123");
    strcpy(s.ha_token, TOKEN);
    strcpy(s.dev_key, "a2V5a2V5a2V5a2V5");
    strcpy(s.web_pass, "webpass-456");
    strcpy(s.map[ER_STATUS], "sensor.my_status");
    char *j = settings_json(&s, false);
    CHECK(j != NULL);
    if (!j) return;
    CHECK(strstr(j, "\"ha_token\":\"set\"") != NULL);
    CHECK(strstr(j, "\"wifi_pass\":\"set\"") != NULL);
    CHECK(strstr(j, "\"dev_key\":\"set\"") != NULL);
    CHECK(strstr(j, "\"web_pass\":\"set\"") != NULL);
    CHECK(strstr(j, "SECRETTOKENBODY") == NULL);
    CHECK(strstr(j, "eyJhbGci") == NULL);
    CHECK(strstr(j, "wifipass") == NULL);
    CHECK(strstr(j, "webpass") == NULL);
    CHECK(strstr(j, "a2V5a2V5") == NULL);
    CHECK(strstr(j, "\"ha_url\":\"http://ha.local:8123\"") != NULL);
    CHECK(strstr(j, "\"status\":\"sensor.my_status\"") != NULL);
    free(j);
    s.ha_token[0] = 0;
    j = settings_json(&s, true);
    CHECK(j && strstr(j, "\"ha_token\":\"not set\"") && strstr(j, "\"controls_locked\":true"));
    free(j);
}

static void test_form_parse(void)
{
    char v[16];
    CHECK(form_get("a=1&wifi_ssid=My+Net%2B5&b=2", "wifi_ssid", v, sizeof v) && !strcmp(v, "My Net+5"));
    CHECK(form_get("a=1&b=x%26y%3Dz", "b", v, sizeof v) && !strcmp(v, "x&y=z"));
    CHECK(form_get("a=", "a", v, sizeof v) && v[0] == 0);
    CHECK(!form_get("aa=1", "a", v, sizeof v) && v[0] == 0);   /* a key that only starts with the name */
    CHECK(!form_get("xa=1", "a", v, sizeof v));                 /* or only ends with it */
    CHECK(form_get("a", "a", v, sizeof v) && v[0] == 0);        /* no '=' */
    CHECK(form_get("k=%zz%4", "k", v, sizeof v) && !strcmp(v, "%zz%4")); /* bad escapes kept as is */
    CHECK(form_get("k=0123456789abcdefXYZ&z=1", "k", v, sizeof v) && !strcmp(v, "0123456789abcde")); /* truncated */
    CHECK(form_get("k=%00x", "k", v, sizeof v) && v[0] == 0);   /* a NUL ends the value */

    /* through the settings form, starting from a complete HA setup */
    settings_t s;
    configured(&s);
    bool restart = false;
    char err[96];
    char body[700] = "wifi_ssid=";
    for (int i = 0; i < 40; i++) strcat(body, "S");
    CHECK(!settings_apply_form(&s, body, false, &restart, err, sizeof err) && strstr(err, "too long")); /* refused */
    CHECK(!strcmp(s.wifi_ssid, "Home"));
    CHECK(settings_apply_form(&s, "tz=CET-1CEST%2CM3.5.0%2CM10.5.0%2F3&dim_s=30&bright=90&tile0=2&tile1=-1&map_status=sensor.x_y",
                              false, &restart, err, sizeof err));
    CHECK(!strcmp(s.tz, "CET-1CEST,M3.5.0,M10.5.0/3") && s.dim_s == 30 && s.bright == 90 && !restart);
    CHECK(s.tiles[0] == 2 && s.tiles[1] == -1 && !strcmp(s.map[ER_STATUS], "sensor.x_y"));
    CHECK(settings_apply_form(&s, "wifi_ssid=Other", false, &restart, err, sizeof err) && restart);

    /* all or none: one bad field changes nothing */
    settings_t before = s;
    CHECK(!settings_apply_form(&s, "bright=99&dim_s=abc", false, &restart, err, sizeof err) && err[0]);
    CHECK(!memcmp(&before, &s, sizeof s));
    CHECK(!settings_apply_form(&s, "bright=0", false, &restart, err, sizeof err));   /* 1-100 % */
    CHECK(!settings_apply_form(&s, "bright=101", false, &restart, err, sizeof err));
    CHECK(!settings_apply_form(&s, "tile0=9", false, &restart, err, sizeof err));
    CHECK(!settings_apply_form(&s, "map_status=sensor.x%22%3Cscript", false, &restart, err, sizeof err));
    CHECK(!settings_apply_form(&s, "hostname=Bad_Name", false, &restart, err, sizeof err));
    /* host[:port], the port 1..65535 */
    CHECK(!settings_apply_form(&s, "dev_host=m.local%3A0", false, &restart, err, sizeof err));
    CHECK(!settings_apply_form(&s, "dev_host=m.local%3A65536", false, &restart, err, sizeof err));
    CHECK(!settings_apply_form(&s, "dev_host=m.local%3A", false, &restart, err, sizeof err));
    CHECK(!settings_apply_form(&s, "dev_host=m.local%3A60x3", false, &restart, err, sizeof err));
    CHECK(!settings_apply_form(&s, "dev_host=%3A6053", false, &restart, err, sizeof err));
    CHECK(!settings_apply_form(&s, "dev_host=m.local%3A60%3A53", false, &restart, err, sizeof err));
    CHECK(!settings_apply_form(&s, "dev_host=m.local%3A123456", false, &restart, err, sizeof err));
    {
        settings_t p = s;
        CHECK(settings_apply_form(&p, "dev_host=192.0.2.7%3A6054", false, &restart, err, sizeof err) &&
              !strcmp(p.dev_host, "192.0.2.7:6054"));
    }
    CHECK(!settings_apply_form(&s, "mode=0", false, &restart, err, sizeof err));
    CHECK(!settings_apply_form(&s, "wifi_ssid=Net%0A", false, &restart, err, sizeof err)); /* control characters */
    CHECK(!settings_apply_form(&s, "ha_token=tok%0D%0A", false, &restart, err, sizeof err));
    CHECK(!memcmp(&before, &s, sizeof s));

    /* completeness per mode */
    CHECK(!settings_apply_form(&s, "wifi_ssid=", false, &restart, err, sizeof err) && strstr(err, "Wi-Fi"));
    CHECK(!settings_apply_form(&s, "ha_url=", false, &restart, err, sizeof err));
    CHECK(!settings_apply_form(&s, "ha_token_clear=1", false, &restart, err, sizeof err));
    CHECK(!settings_apply_form(&s, "mode=2", false, &restart, err, sizeof err) && strstr(err, "machine"));
    CHECK(settings_apply_form(&s, "mode=2&dev_host=m.local", false, &restart, err, sizeof err) && restart && s.mode == 2);
    CHECK(settings_apply_form(&s, "mode=1", false, &restart, err, sizeof err) && s.mode == 1);
    CHECK(!memcmp(s.ha_token, TOKEN, sizeof TOKEN));

    /* secrets: empty keeps, _clear empties, the web password stays */
    CHECK(settings_apply_form(&s, "ha_token=&wifi_pass=", false, &restart, err, sizeof err) && !strcmp(s.ha_token, TOKEN));
    CHECK(settings_apply_form(&s, "ha_token=new%2Btok", false, &restart, err, sizeof err) && !strcmp(s.ha_token, "new+tok"));
    strcpy(s.dev_key, "a2V5");
    CHECK(settings_apply_form(&s, "dev_key_clear=1", false, &restart, err, sizeof err) && !s.dev_key[0]);
    CHECK(!settings_apply_form(&s, "web_pass_clear=1", false, &restart, err, sizeof err) && !strcmp(s.web_pass, "webpass-456"));
    CHECK(!settings_apply_form(&s, "web_pass=short", false, &restart, err, sizeof err) && strstr(err, "8"));
    CHECK(settings_apply_form(&s, "web_pass=longenough", false, &restart, err, sizeof err) && !strcmp(s.web_pass, "longenough"));
    restart = true;
    CHECK(settings_apply_form(&s, "bright=10", false, &restart, err, sizeof err) && !restart); /* no restart needed */

    /* a secret never follows a changed destination */
    strcpy(s.ha_token, TOKEN);
    CHECK(!settings_apply_form(&s, "ha_url=ws%3A%2F%2Fother%3A8123", false, &restart, err, sizeof err)); /* token gone: incomplete */
    CHECK(!strcmp(s.ha_token, TOKEN) && !strcmp(s.ha_url, "http://ha.local:8123"));
    CHECK(settings_apply_form(&s, "ha_url=ws%3A%2F%2Fother%3A8123&ha_token=tok2", false, &restart, err, sizeof err));
    CHECK(!strcmp(s.ha_token, "tok2"));
    CHECK(settings_apply_form(&s, "ha_url=ws%3A%2F%2Fother%3A8123", false, &restart, err, sizeof err) && !strcmp(s.ha_token, "tok2")); /* same */
    strcpy(s.dev_host, "m.local");
    strcpy(s.dev_key, "a2V5");
    CHECK(settings_apply_form(&s, "dev_host=n.local", false, &restart, err, sizeof err) && !s.dev_key[0]);
    strcpy(s.dev_key, "a2V5");
    CHECK(settings_apply_form(&s, "dev_host=o.local&dev_key=b2V5", false, &restart, err, sizeof err) && !strcmp(s.dev_key, "b2V5"));

    /* controls: the lock wins */
    CHECK(settings_apply_form(&s, "controls=1", true, &restart, err, sizeof err) && !s.controls);
    CHECK(settings_apply_form(&s, "controls=1", false, &restart, err, sizeof err) && s.controls);
    CHECK(settings_apply_form(&s, "controls=0", false, &restart, err, sizeof err) && !s.controls);
}

static void test_setup(void)
{
    settings_t s;
    settings_defaults(&s);
    char err[96];
    CHECK(!settings_apply_setup(&s, "wifi_ssid=Net&wifi_pass=pw12345678&mode=1&ha_url=http%3A%2F%2Fha%3A8123&web_pass=abcdefgh",
                                err, sizeof err)); /* no token */
    CHECK(!settings_is_configured(&s) && !s.wifi_ssid[0]);
    CHECK(!settings_apply_setup(&s, "wifi_ssid=Net&mode=1&ha_url=http%3A%2F%2Fha&ha_token=t&web_pass=short", err, sizeof err));
    CHECK(!settings_apply_setup(&s, "wifi_ssid=Net&mode=1&ha_url=ftp%3A%2F%2Fha&ha_token=t&web_pass=abcdefgh", err, sizeof err));
    CHECK(!settings_apply_setup(&s, "wifi_ssid=Net&mode=1&ha_url=http%3A%2F%2Fha&ha_token=t&web_pass=abcdefgh&bright=1",
                                err, sizeof err)); /* not a setup field */
    CHECK(settings_apply_setup(&s, "wifi_ssid=Net&wifi_pass=pw12345678&mode=1&ha_url=http%3A%2F%2Fha%3A8123&ha_token=tok&web_pass=abcdefgh",
                               err, sizeof err));
    CHECK(settings_is_configured(&s) && s.mode == 1 && !strcmp(s.ha_token, "tok") && !strcmp(s.web_pass, "abcdefgh"));
    settings_defaults(&s);
    CHECK(settings_apply_setup(&s, "wifi_ssid=Net&mode=2&dev_host=machine.local&dev_key=&web_pass=abcdefgh", err, sizeof err));
    CHECK(settings_is_configured(&s) && s.mode == 2 && !strcmp(s.dev_host, "machine.local"));
    /* the portal never reuses a stored secret */
    configured(&s);
    s.wifi_ssid[0] = 0; /* not configured any more: the portal opens with the secrets still stored */
    CHECK(!settings_apply_setup(&s, "wifi_ssid=Net&mode=1&ha_url=ws%3A%2F%2Fattacker&web_pass=abcdefgh", err, sizeof err));
    CHECK(!strcmp(s.ha_token, TOKEN));
    CHECK(!settings_apply_setup(&s, "wifi_ssid=Net&mode=1&ha_url=http%3A%2F%2Fha.local%3A8123&ha_token=&web_pass=abcdefgh", err, sizeof err));
    CHECK(!settings_apply_setup(&s, "wifi_ssid=Net&mode=1&ha_url=http%3A%2F%2Fha.local%3A8123&ha_token=t2", err, sizeof err)); /* web pass */
    CHECK(settings_apply_setup(&s, "wifi_ssid=Net&mode=1&ha_url=http%3A%2F%2Fha.local%3A8123&ha_token=t2&web_pass=abcdefgh", err, sizeof err));
    CHECK(!strcmp(s.ha_token, "t2") && !s.wifi_pass[0] && !strcmp(s.web_pass, "abcdefgh")); /* stored Wi-Fi password dropped */
    configured(&s);
    strcpy(s.dev_key, "a2V5");
    s.wifi_ssid[0] = 0;
    CHECK(settings_apply_setup(&s, "wifi_ssid=Net&mode=2&dev_host=m.local&web_pass=abcdefgh", err, sizeof err));
    CHECK(!s.dev_key[0] && !s.ha_token[0]);
}

/* The portal reopened on a configured panel: the current web password first, then only the Wi-Fi changes */
static void test_setup_reopen(void)
{
    settings_t s, before;
    configured(&s);
    strcpy(s.hostname, "coffee-panel-ab12");
    s.bright = 42;
    before = s;
    char err[96];
    lockout_t l = {0};
    const char *good = "Basic cGFuZWw6d2VicGFzcy00NTY=", *bad = "Basic cGFuZWw6d3Jvbmc="; /* panel:webpass-456, panel:wrong */
    /* the gate */
    CHECK(web_setup_gate(false, true, NULL, "", &l, 1000) == 0);            /* first setup: no password yet */
    CHECK(web_setup_gate(false, false, NULL, "", &l, 1000) == 403);         /* CSRF in every case */
    CHECK(web_setup_gate(true, true, NULL, s.web_pass, &l, 1000) == 401);   /* reopened, no auth */
    CHECK(web_setup_gate(true, true, bad, s.web_pass, &l, 1000) == 401);
    CHECK(web_setup_gate(true, false, good, s.web_pass, &l, 1000) == 403);
    CHECK(web_setup_gate(true, true, good, "", &l, 1000) == 403);           /* nothing to check against */
    CHECK(web_setup_gate(true, true, good, s.web_pass, &l, 1000) == 0);
    for (int i = 0; i < 4; i++) web_setup_gate(true, true, bad, s.web_pass, &l, 2000 + i); /* 5 wrong within 60 s */
    CHECK(web_setup_gate(true, true, good, s.web_pass, &l, 3000) == 429);
    CHECK(web_setup_gate(true, true, good, s.web_pass, &l, 2004 + LOCKOUT_MS) == 0);
    /* the form: Wi-Fi fields only, all or none */
    CHECK(!settings_apply_wifi(&s, "wifi_ssid=New&wifi_pass=newpass-1&web_pass=attacker1", err, sizeof err));
    CHECK(!settings_apply_wifi(&s, "wifi_ssid=New&mode=1&ha_url=http%3A%2F%2Fevil&ha_token=x", err, sizeof err));
    CHECK(!settings_apply_wifi(&s, "wifi_ssid=New&wifi_pass_clear=1", err, sizeof err));
    CHECK(!settings_apply_wifi(&s, "wifi_pass=x", err, sizeof err) && strstr(err, "Wi-Fi name"));
    CHECK(!settings_apply_wifi(&s, "wifi_ssid=&wifi_pass=x", err, sizeof err));
    CHECK(!settings_apply_wifi(&s, "wifi_ssid=0123456789012345678901234567890123", err, sizeof err)); /* 34 > 32 */
    CHECK(!settings_apply_wifi(&s, "wifi_ssid=A%0AB", err, sizeof err));
    CHECK(!memcmp(&s, &before, sizeof s));
    CHECK(settings_apply_wifi(&s, "wifi_ssid=New+Net&wifi_pass=newpass-1", err, sizeof err));
    CHECK(!strcmp(s.wifi_ssid, "New Net") && !strcmp(s.wifi_pass, "newpass-1"));
    /* every other setting and secret kept */
    CHECK(!strcmp(s.ha_token, TOKEN) && !strcmp(s.web_pass, "webpass-456") && !strcmp(s.ha_url, before.ha_url) &&
          s.mode == 1 && s.bright == 42 && !strcmp(s.hostname, "coffee-panel-ab12") && settings_is_configured(&s));
    settings_t t = s;
    memcpy(t.wifi_ssid, before.wifi_ssid, sizeof t.wifi_ssid);
    memcpy(t.wifi_pass, before.wifi_pass, sizeof t.wifi_pass);
    CHECK(!memcmp(&t, &before, sizeof t));
    CHECK(settings_apply_wifi(&s, "wifi_ssid=Open", err, sizeof err) && !s.wifi_pass[0]); /* an open network */
}

static void test_settings_seed(void)
{
    settings_t s;
    settings_defaults(&s);
    strcpy(s.wifi_ssid, "Mine");
    settings_seed_t seed = {.wifi_ssid = "Conf", .wifi_pass = "confpass", .ha_url = "http://h:8123", .ha_token = "tk",
                            .tz = "EET-2", .web_pass = "", .hostname = "coffee-panel"};
    CHECK(settings_seed(&s, &seed));
    CHECK(!strcmp(s.wifi_ssid, "Mine"));                 /* a set field stays */
    CHECK(!strcmp(s.wifi_pass, "confpass") && !strcmp(s.ha_token, "tk") && !strcmp(s.hostname, "coffee-panel"));
    CHECK(!s.web_pass[0] && !s.dev_host[0]);               /* "" and NULL seed nothing */
    CHECK(s.mode == 1 && !strcmp(s.tz, "EET-2"));
    strcpy(s.tz, "CET-1");
    s.mode = 2;
    seed.tz = "EET-2";
    CHECK(!settings_seed(&s, &seed));                      /* nothing left to fill */
    CHECK(!strcmp(s.tz, "CET-1") && s.mode == 2);
    settings_defaults(&s);
    settings_seed_t dev = {.dev_host = "m.local"};
    CHECK(settings_seed(&s, &dev) && s.mode == 2);
    settings_defaults(&s);
    settings_seed_t url_only = {.ha_url = "http://h"};
    CHECK(settings_seed(&s, &url_only) && s.mode == 0);    /* no token: setup still needed */
    /* defaults */
    settings_defaults(&s);
    CHECK(s.dim_s == 120 && s.off_s == 600 && s.grease_days == 60 && s.grease_days_heavy == 30 && s.aqua_days == 90 &&
          s.aqua_cups == 600 && !strcmp(s.tz, "UTC0") && s.tiles[0] == -1 && s.tiles[3] == -1 && !s.map[0][0] && s.mode == 0);
    uint8_t mac[6] = {1, 2, 3, 4, 0xab, 0x0c};
    char hn[32];
    settings_default_hostname(hn, sizeof hn, mac);
    CHECK(!strcmp(hn, "coffee-panel-ab0c"));
}

static void test_settings_blob(void)
{
    static uint8_t blob[SETTINGS_BLOB_MAX];
    settings_t a, b;
    settings_defaults(&a);
    strcpy(a.ha_url, "http://x");
    a.bright = 77;
    size_t n = settings_pack(&a, blob, sizeof blob);
    CHECK(n == SETTINGS_BLOB_MAX);
    settings_defaults(&b);
    CHECK(settings_unpack(&b, blob, n) && !memcmp(&a, &b, sizeof a));
    blob[sizeof(settings_hdr_t) + 5] ^= 1; /* one bit flipped */
    settings_defaults(&b);
    CHECK(!settings_unpack(&b, blob, n) && b.bright != 77);
    blob[sizeof(settings_hdr_t) + 5] ^= 1;
    CHECK(!settings_unpack(&b, blob, n - 1));            /* truncated */
    blob[0] ^= 0xff;
    CHECK(!settings_unpack(&b, blob, n));                /* bad magic */
    blob[0] ^= 0xff;
    {
        settings_hdr_t h;
        memcpy(&h, blob, sizeof h);
        h.version = SETTINGS_VERSION + 1; /* another layout: never read as this one, even with a good CRC */
        memcpy(blob, &h, sizeof h);
        CHECK(!settings_unpack(&b, blob, n));
        h.version = SETTINGS_VERSION;
        memcpy(blob, &h, sizeof h);
        CHECK(settings_unpack(&b, blob, n));
    }
    CHECK(settings_crc32("123456789", 9) == 0xCBF43926u);
    CHECK(settings_pack(&a, blob, sizeof blob - 1) == 0);
}

static void test_csrf(void)
{
    CHECK(web_csrf_ok("1", NULL, NULL, "coffee-panel.local"));                              /* curl, tools */
    CHECK(web_csrf_ok("1", "http://coffee-panel.local", NULL, "coffee-panel.local"));       /* the page */
    CHECK(web_csrf_ok("1", NULL, "http://coffee-panel.local/", "coffee-panel.local"));
    CHECK(web_csrf_ok("1", NULL, "http://192.0.2.5/x", "192.0.2.5"));
    CHECK(!web_csrf_ok(NULL, NULL, NULL, "coffee-panel.local"));                            /* missing header */
    CHECK(!web_csrf_ok("0", NULL, NULL, "coffee-panel.local"));
    CHECK(!web_csrf_ok("1", "http://evil.example", NULL, "coffee-panel.local"));           /* cross origin */
    CHECK(!web_csrf_ok("1", "http://coffee-panel.local.evil.example", NULL, "coffee-panel.local"));
    CHECK(!web_csrf_ok("1", "null", NULL, "coffee-panel.local"));
    CHECK(!web_csrf_ok("1", "https://coffee-panel.local", NULL, "coffee-panel.local"));
    CHECK(!web_csrf_ok("1", NULL, "http://evil.example/coffee-panel.local", "coffee-panel.local"));
    CHECK(!web_csrf_ok("1", NULL, "http://coffee-panel.localx/", "coffee-panel.local"));
    CHECK(!web_csrf_ok("1", "http://evil.example", "http://coffee-panel.local/", "coffee-panel.local")); /* Origin first */
    CHECK(!web_csrf_ok("1", NULL, NULL, NULL));
}

static void test_lockout(void)
{
    lockout_t l = {0};
    int64_t t = 1000000;
    for (int i = 0; i < 4; i++) lockout_fail(&l, t + i * 1000);
    CHECK(!lockout_blocked(&l, t + 5000));
    lockout_fail(&l, t + 5000);                        /* 5th within 60 s */
    CHECK(lockout_blocked(&l, t + 5001) && lockout_blocked(&l, t + 34999));
    CHECK(!lockout_blocked(&l, t + 35000));            /* 30 s later */
    lockout_fail(&l, t + 36000);
    CHECK(!lockout_blocked(&l, t + 36001));            /* a fresh count */
    lockout_t m = {0};
    for (int i = 0; i < 10; i++) lockout_fail(&m, t + i * 20000); /* one each 20 s: never 5 in 60 s */
    CHECK(!lockout_blocked(&m, t + 200000));
}

static void test_ct_equal(void)
{
    CHECK(web_ct_equal("secret", "secret", 64));
    CHECK(!web_ct_equal("secret", "secreT", 64));
    CHECK(!web_ct_equal("secret", "secret2", 64));
    CHECK(!web_ct_equal("", "x", 64));
    CHECK(web_ct_equal("", "", 64));
    CHECK(!web_ct_equal("abcd", "abcd", 4)); /* at max: refused, never a cut compare */
}

static void test_diff_and_blob_strings(void)
{
    settings_t a, b;
    settings_defaults(&a);
    b = a;
    CHECK(settings_diff(&a, &b) == 0);
    strcpy(b.map[ER_POWER], "switch.x");
    b.tiles[2] = 1;
    b.dim_s = 5;
    b.controls = !a.controls;
    CHECK(settings_diff(&a, &b) == (SET_CH_MAP | SET_CH_TILES | SET_CH_DISPLAY | SET_CH_CONTROLS));
    /* a stored blob with unterminated strings (valid CRC) comes back terminated */
    settings_t bad;
    memset(&bad, 'A', sizeof bad);
    static uint8_t blob[SETTINGS_BLOB_MAX];
    size_t n = settings_pack(&bad, blob, sizeof blob);
    settings_defaults(&b);
    CHECK(settings_unpack(&b, blob, n));
    CHECK(strlen(b.wifi_ssid) == sizeof b.wifi_ssid - 1 && strlen(b.ha_token) == sizeof b.ha_token - 1 &&
          strlen(b.hostname) == sizeof b.hostname - 1 && strlen(b.map[ER_COUNT - 1]) == sizeof b.map[0] - 1);
}

static void test_basic_auth(void)
{
    CHECK(web_basic_ok("Basic YWRtaW46c2VjcmV0", "secret"));   /* admin:secret */
    CHECK(web_basic_ok("Basic OnNlY3JldA==", "secret"));       /* :secret */
    CHECK(!web_basic_ok("Basic YWRtaW46c2VjcmV0", "secreT"));
    CHECK(!web_basic_ok("Basic YWRtaW46c2VjcmV0", "secre"));
    CHECK(!web_basic_ok("Basic YWRtaW46", ""));                /* empty password never matches */
    CHECK(!web_basic_ok("Bearer YWRtaW46c2VjcmV0", "secret"));
    CHECK(!web_basic_ok("Basic !!!!", "secret"));
    CHECK(!web_basic_ok(NULL, "secret"));
}

int main(void)
{
    test_web_redact();
    test_form_parse();
    test_setup();
    test_setup_reopen();
    test_settings_seed();
    test_settings_blob();
    test_basic_auth();
    test_csrf();
    test_lockout();
    test_ct_equal();
    test_diff_and_blob_strings();
    printf("test_web: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
