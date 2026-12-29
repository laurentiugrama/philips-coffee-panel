/* Direct mode: the device's list of entities maps to roles and capabilities (rc_avail, can_power, can_stop);
   a manual mapping wins; discovery JSON for the web dropdowns; nothing is sent with the controls off. */
#include <stdio.h>
#include <string.h>

#include "backend.h"
#include "coffee.h"
#include "direct.h"
#include "settings.h"

static int fails, checks;
#define CHECK(c)                                                                  \
    do {                                                                          \
        checks++;                                                                 \
        if (!(c)) {                                                               \
            fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); \
            fails++;                                                              \
        }                                                                         \
    } while (0)

/* the local store's NVS: nothing kept */
bool store_nvs_get(const char *key, void *buf, size_t *n) { (void)key, (void)buf, (void)n; return false; }
void store_nvs_set(const char *key, const void *buf, size_t n) { (void)key, (void)buf, (void)n; }
void store_nvs_commit(void) {}

static uint32_t next_key = 1000;

static void ent(esph_kind_t kind, const char *oid, const char *name)
{
    esph_entity_t e = {.key = next_key++};
    snprintf(e.object_id, sizeof e.object_id, "%s", oid);
    snprintf(e.name, sizeof e.name, "%s", name);
    direct_map_entity(kind, &e);
}

/* the component's entities, as tools/fake_esphome/server.py lists them; skip: object ids left out */
static void component(const char *const *skip)
{
    static const char *const BUTTONS[] = {"play_pause", "make_espresso", "select_espresso", "make_espresso_2x",
                                          "select_espresso_2x", "make_coffee", "select_coffee", "make_coffee_2x",
                                          "select_coffee_2x", "make_americano", "make_cappuccino",
                                          "make_latte_macchiato", "select_latte_macchiato", "make_hot_water"};
    direct_map_reset();
    ent(ESPH_KIND_TEXT_SENSOR, "status", "Status");
    ent(ESPH_KIND_SWITCH, "power", "Power");
    ent(ESPH_KIND_SENSOR, "water_level", "Water level"); /* not a role: not kept */
    for (size_t i = 0; i < sizeof BUTTONS / sizeof BUTTONS[0]; i++) {
        bool left_out = false;
        for (const char *const *s = skip; s && *s; s++) left_out |= !strcmp(*s, BUTTONS[i]);
        if (!left_out) ent(ESPH_KIND_BUTTON, BUTTONS[i], BUTTONS[i]);
    }
    direct_map_done();
}

static void test_defaults(void)
{
    component(NULL);
    for (int r = 0; r < RC_COUNT; r++) CHECK(M.rc_avail[r]);
    CHECK(M.can_power && M.can_stop);
    CHECK(direct_role_key(ER_STATUS) == 1000);
    CHECK(direct_role_key(ER_POWER) == 1001);
    CHECK(direct_role_key(ER_PLAY_PAUSE) == 1003);
    CHECK(M.n_tiles == 4 && M.tiles[0] == DR_ESPRESSO && M.tiles[1] == DR_COFFEE && M.tiles[2] == DR_AMERICANO &&
          M.tiles[3] == DR_CAPPUCCINO);
}

static void test_missing(void)
{
    /* no latte, no power switch, no 2x buttons: hidden, not offered */
    static const char *const skip[] = {"make_latte_macchiato", "select_espresso_2x", "select_coffee_2x", NULL};
    direct_map_reset();
    component(skip);
    CHECK(!M.rc_avail[RC_LATTE] && !drink_avail(DR_LATTE));
    CHECK(!M.rc_avail[RC_ESPRESSO_2X] && !M.rc_avail[RC_COFFEE_2X]);
    CHECK(M.rc_avail[RC_ESPRESSO] && M.rc_avail[RC_HOT_WATER]);

    direct_map_reset();
    ent(ESPH_KIND_TEXT_SENSOR, "status", "Status");
    ent(ESPH_KIND_BUTTON, "make_espresso", "Make Espresso");
    ent(ESPH_KIND_BUTTON, "select_espresso_2x", "Select 2x"); /* select needs Play/Pause, which is missing */
    ent(ESPH_KIND_BUTTON, "power", "Power");                  /* a button, not the power switch */
    ent(ESPH_KIND_SWITCH, "status", "Status switch");         /* the wrong kind for the status */
    direct_map_done();
    CHECK(M.rc_avail[RC_ESPRESSO] && !M.rc_avail[RC_ESPRESSO_2X]);
    CHECK(!M.can_power && !M.can_stop);
    CHECK(direct_role_key(ER_STATUS) == next_key - 5);
    CHECK(direct_role_key(ER_POWER) == 0);
    CHECK(M.n_tiles == 1 && M.tiles[0] == DR_ESPRESSO);
}

static void test_select_play_pause(void)
{
    direct_map_reset();
    ent(ESPH_KIND_TEXT_SENSOR, "status", "Status");
    ent(ESPH_KIND_BUTTON, "select_play_pause", "Play/Pause");
    ent(ESPH_KIND_BUTTON, "select_coffee_2x", "2x Coffee");
    direct_map_done();
    CHECK(M.can_stop);
    CHECK(direct_role_key(ER_PLAY_PAUSE) == next_key - 2);
    CHECK(M.rc_avail[RC_COFFEE_2X]);
}

static void test_manual_map(void)
{
    snprintf(S.map[ER_START_0 + RC_ESPRESSO], sizeof S.map[0], "my_espresso");
    snprintf(S.map[ER_STATUS], sizeof S.map[0], "machine_state");
    snprintf(S.map[ER_START_0 + RC_LATTE], sizeof S.map[0], "select_latte_macchiato");
    component(NULL);
    CHECK(!M.rc_avail[RC_ESPRESSO]); /* mapped to an entity the device does not have: the default does not count */
    CHECK(direct_role_key(ER_STATUS) == 0);
    CHECK(M.rc_avail[RC_LATTE]);     /* a select button: Play/Pause starts it */
    uint32_t k = next_key;
    ent(ESPH_KIND_BUTTON, "my_espresso", "My Espresso");
    ent(ESPH_KIND_TEXT_SENSOR, "machine_state", "Machine state");
    direct_map_done();
    CHECK(M.rc_avail[RC_ESPRESSO]);
    CHECK(direct_role_key(ER_START_0 + RC_ESPRESSO) == k);
    CHECK(direct_role_key(ER_STATUS) == k + 1);

    char buf[4096];
    size_t n = BACKEND_DIRECT.discovery_json(buf, sizeof buf);
    CHECK(n == strlen(buf) && n > 0);
    CHECK(strstr(buf, "{\"id\":\"my_espresso\",\"name\":\"My Espresso\",\"domain\":\"button\"}") != NULL);
    CHECK(strstr(buf, "{\"id\":\"status\",\"name\":\"Status\",\"domain\":\"sensor\"}") != NULL);
    CHECK(strstr(buf, "{\"key\":\"make_espresso\",\"domain\":\"button\",\"current\":\"my_espresso\"}") != NULL);
    CHECK(strstr(buf, "{\"key\":\"status\",\"domain\":\"sensor\",\"current\":\"machine_state\"}") != NULL);
    CHECK(strstr(buf, "{\"key\":\"select_espresso_2x\",\"domain\":\"button\",\"current\":\"select_espresso_2x\"}") != NULL);
    CHECK(strstr(buf, "water_level") == NULL);
    CHECK(BACKEND_DIRECT.discovery_json(buf, 64) == 0 && buf[0] == 0);
    memset(S.map, 0, sizeof S.map);

    direct_map_reset();
    ent(ESPH_KIND_BUTTON, "quote\"name", "Back\\slash\n");
    n = BACKEND_DIRECT.discovery_json(buf, sizeof buf);
    CHECK(strstr(buf, "{\"id\":\"quote\\\"name\",\"name\":\"Back\\\\slash\\u000a\",\"domain\":\"button\"}") != NULL);
}

static void test_tiles(void)
{
    const int8_t want[4] = {DR_HOT_WATER, DR_LATTE, DR_ESPRESSO, -1};
    memcpy(S.tiles, want, sizeof want);
    static const char *const skip[] = {"make_latte_macchiato", NULL};
    component(skip);
    CHECK(M.n_tiles == 2 && M.tiles[0] == DR_HOT_WATER && M.tiles[1] == DR_ESPRESSO); /* latte missing: left out */
    memset(S.tiles, -1, sizeof S.tiles);
}

static void test_send_rules(void)
{
    component(NULL);
    snprintf(M.status, sizeof M.status, "Idle");
    M.link_up = false;
    coffee_cmd_t drink = {CMD_DRINK, RC_ESPRESSO};
    CHECK(!BACKEND_DIRECT.send(&drink));                            /* link down */
    CHECK(BACKEND_DIRECT.send(&(coffee_cmd_t){CMD_FETCH_CHART, 0})); /* nothing to fetch: the store has the charts */
    CHECK(!BACKEND_DIRECT.has_history());
    M.link_up = true;
    settings_set_controls(false);
    CHECK(!BACKEND_DIRECT.send(&drink));
    CHECK(!BACKEND_DIRECT.send(&(coffee_cmd_t){CMD_POWER, 0}));
    CHECK(!BACKEND_DIRECT.send(&(coffee_cmd_t){CMD_MAINT_DONE, MT_GREASE}));
    CHECK(!M.script_busy);
    settings_set_controls(true);
    CHECK(BACKEND_DIRECT.send(&drink));
    CHECK(M.script_busy);
    CHECK(!BACKEND_DIRECT.send(&drink)); /* one at a time */
    CHECK(!BACKEND_DIRECT.send(&(coffee_cmd_t){CMD_STOP, 0})); /* not brewing */
    direct_reset();
    CHECK(!M.script_busy);
    component(NULL);
    M.link_up = true;
    CHECK(!BACKEND_DIRECT.send(&(coffee_cmd_t){CMD_DRINK, RC_COUNT}));
    snprintf(M.status, sizeof M.status, "Brewing Coffee");
    CHECK(!BACKEND_DIRECT.send(&drink)); /* not ready */
    CHECK(BACKEND_DIRECT.send(&(coffee_cmd_t){CMD_STOP, 0}));
    model_set_demo(true);
    CHECK(!BACKEND_DIRECT.send(&(coffee_cmd_t){CMD_STOP, 0}));
    model_set_demo(false);
    direct_reset();

    /* the queue holds 4 commands until the client task runs them */
    component(NULL);
    M.link_up = true;
    snprintf(M.status, sizeof M.status, "Idle");
    for (int i = 0; i < 4; i++) CHECK(BACKEND_DIRECT.send(&(coffee_cmd_t){CMD_POWER, 0}));
    CHECK(!BACKEND_DIRECT.send(&(coffee_cmd_t){CMD_POWER, 0}));
    direct_reset();
}

/* an API key that is not base64 of 32 bytes: no connection tried, the longest backoff */
static void test_bad_key(void)
{
    BACKEND_DIRECT.start();
    snprintf(S.dev_host, sizeof S.dev_host, "127.0.0.1:1");
    snprintf(S.dev_key, sizeof S.dev_key, "not-a-key");
    direct_step(0);
    direct_status_t st;
    direct_status(&st);
    CHECK(!st.connected && st.backoff_ms == 60000);
    CHECK(strstr(st.error, "not a valid base64 key") != NULL);
    direct_reset();
    snprintf(S.dev_host, sizeof S.dev_host, "127.0.0.1:99999");
    S.dev_key[0] = 0;
    direct_step(0);
    direct_status(&st);
    CHECK(strstr(st.error, "bad port") != NULL);
    direct_reset();
    S.dev_host[0] = 0;
}

int main(void)
{
    model_init();
    settings_set_controls(true);
    memset(S.tiles, -1, sizeof S.tiles); /* -1: default tiles */
    backend_select(&BACKEND_DIRECT);
    test_defaults();
    test_missing();
    test_select_play_pause();
    test_manual_map();
    test_tiles();
    test_send_rules();
    test_bad_key();
    printf("test_direct_map: %d checks, %s\n", checks, fails ? "FAIL" : "ok");
    return fails ? 1 : 0;
}
