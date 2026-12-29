/* Host tests for Home Assistant mode: discovery (ha_discovery.c), the mapping, commands to the machine's entities,
   the local store when HA has no package, and the drink sequence's guards. Fixtures: ha_registry.json (the answer
   of config/entity_registry/list_for_display) and ha_snapshot_machine.json (subscribe_entities' first "a"), a machine
   whose entities HA calls "barista_*". */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "backend.h"
#include "hub.h"
#include "roles.h"
#include "settings.h"

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

void stub_set_now_ms(int64_t ms);
void settings_test_lock(bool on);
void nvs_mem_clear(void);
void coffee_parse_test_reset(void);

static const char *s_dir = "test/host";
static char s_sent[2048], s_all[8192];
static int s_sent_kind = -1, s_sent_n;
int hub_ha_call(cJSON *msg, int kind)
{
    char *t = cJSON_PrintUnformatted(msg);
    snprintf(s_sent, sizeof s_sent, "%s", t);
    size_t n = strlen(s_all);
    snprintf(s_all + n, sizeof s_all - n, "%s\n", t);
    free(t);
    s_sent_kind = kind;
    s_sent_n++;
    cJSON_Delete(msg);
    return 1;
}
static void sent_reset(void) { s_sent[0] = s_all[0] = 0; s_sent_kind = -1; s_sent_n = 0; }

static cJSON *load(const char *name)
{
    char path[256];
    snprintf(path, sizeof path, "%s/%s", s_dir, name);
    FILE *f = fopen(path, "rb");
    if (!f) { printf("FAIL cannot open %s\n", path); fails++; return NULL; }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    char *b = malloc(n + 1);
    if (fread(b, 1, n, f) != (size_t)n) n = 0;
    b[n] = 0; fclose(f);
    cJSON *j = cJSON_Parse(b);
    free(b);
    if (!j) { printf("FAIL bad JSON %s\n", path); fails++; }
    return j;
}

static void event(const char *json) { cJSON *j = cJSON_Parse(json); coffee_on_event(j); cJSON_Delete(j); }
static void status(const char *st)
{
    char b[200], id[96];
    roles_entity_id(ER_STATUS, id, sizeof id);
    snprintf(b, sizeof b, "{\"c\":{\"%s\":{\"+\":{\"s\":\"%s\"}}}}", id, st);
    event(b);
}
static int64_t s_now = 1000000;
static void advance(int64_t ms) { s_now += ms; stub_set_now_ms(s_now); }

/* a new connection: the registry's answer (NULL: refused), then the subscription's first snapshot */
static void connect(const cJSON *registry, const char *snapshot)
{
    coffee_on_result(K_REGISTRY, registry);
    coffee_on_link(true);
    cJSON *snap = load(snapshot);
    coffee_on_event(snap);
    cJSON_Delete(snap);
}

static void fresh(void)
{
    model_init();
    coffee_parse_test_reset(); /* package, local store, prefix, Play/Pause name: as after a restart */
    memset(S.map, 0, sizeof S.map);
    memset(S.tiles, -1, sizeof S.tiles);
    settings_test_lock(false);
    settings_set_controls(true);
    sent_reset();
    hub_coffee_start();
}

static bool in_list(const char *id)
{
    cJSON *l = coffee_entity_list(), *it;
    bool found = false;
    cJSON_ArrayForEach(it, l) found |= !strcmp(it->valuestring, id);
    cJSON_Delete(l);
    return found;
}

static void test_ha_no_package(void)
{
    fresh();
    nvs_mem_clear();
    cJSON *reg = load("ha_registry.json");
    CHECK(!BACKEND_HA.has_history() && !coffee_local_store());
    connect(reg, "ha_snapshot_machine.json");
    /* no counter.coffee_panel_* in the snapshot: no HA history, the panel counts drinks itself */
    CHECK(!coffee_has_package() && !BACKEND_HA.has_history() && coffee_local_store());
    CHECK(M.link_up && M.snapshot && !strcmp(M.status, "Idle"));
    /* chart fetches are not sent: the local store keeps the charts */
    sent_reset();
    CHECK(coffee_send(&(coffee_cmd_t){CMD_FETCH_CHART, PER_30D}) && s_sent_n == 0);
    /* a brew of 12 s counts in the local store */
    advance(1000);
    status("Brewing Espresso");
    advance(12000);
    status("Idle");
    CHECK(M.today[DR_ESPRESSO] == 1 && M.month[DR_ESPRESSO] == 1 && M.total[DR_ESPRESSO] == 1);
    CHECK(M.chart[PER_7D].valid && M.chart[PER_7D].v[M.chart[PER_7D].n - 1][DR_ESPRESSO] == 1);
    /* a Stop under 10 s does not */
    status("Brewing Coffee");
    advance(5000);
    status("Idle");
    CHECK(M.today[DR_COFFEE] == 0);
    /* maintenance done goes to the local store, not to HA's input helpers */
    sent_reset();
    CHECK(coffee_send(&(coffee_cmd_t){CMD_MAINT_DONE, MT_GREASE}) && s_sent_n == 0);
    CHECK(M.maint[MT_GREASE].logged && M.maint[MT_GREASE].cups_at == 1);
    /* the link drops: the store sees "unavailable"; a brew in progress then is not counted on its return */
    status("Brewing Coffee");
    advance(15000);
    coffee_on_link(false);
    CHECK(!M.link_up);
    coffee_on_second(); /* the link task's second: no crash with the link down */
    /* the package appears later (installed while the panel ran): HA's counts take over */
    coffee_on_link(true);
    event("{\"a\":{\"counter.coffee_panel_espresso_total\":{\"s\":\"40\",\"lc\":1797640000.0}}}");
    CHECK(coffee_has_package() && BACKEND_HA.has_history() && !coffee_local_store() && M.total[DR_ESPRESSO] == 40);
    sent_reset();
    CHECK(coffee_send(&(coffee_cmd_t){CMD_FETCH_CHART, PER_7D}) && s_sent_kind == K_STATS_7D);
    cJSON_Delete(reg);
}

static void test_ha_discovery(void)
{
    fresh();
    cJSON *reg = load("ha_registry.json");
    /* refused registry (non-admin token on an older HA): the default prefix stays */
    coffee_on_result(K_REGISTRY, NULL);
    CHECK(!strcmp(roles_prefix(), "coffee_machine"));
    /* the registry: the sensor *_status with the component's buttons next to it, not the printer's */
    coffee_on_result(K_REGISTRY, reg);
    CHECK(!strcmp(roles_prefix(), "barista"));
    CHECK(in_list("sensor.barista_status") && in_list("button.barista_make_espresso") &&
          in_list("switch.barista_power") && in_list("counter.coffee_panel_espresso_total"));
    connect(reg, "ha_snapshot_machine.json");
    /* what HA has: four drinks, power and Play/Pause; americano, latte and the 2x drinks are missing */
    CHECK(M.rc_avail[RC_ESPRESSO] && M.rc_avail[RC_COFFEE] && M.rc_avail[RC_CAPPUCCINO] && M.rc_avail[RC_HOT_WATER]);
    CHECK(!M.rc_avail[RC_AMERICANO] && !M.rc_avail[RC_LATTE] && !M.rc_avail[RC_ESPRESSO_2X] && !M.rc_avail[RC_COFFEE_2X]);
    CHECK(M.can_power && M.can_stop);
    CHECK(M.n_tiles == 4 && M.tiles[0] == DR_ESPRESSO && M.tiles[1] == DR_COFFEE && M.tiles[2] == DR_CAPPUCCINO &&
          M.tiles[3] == DR_HOT_WATER);
    CHECK(!strcmp(M.status, "Idle"));

    /* S.map wins: a renamed 2x button, a latte button HA does not have, Play/Pause under another name */
    strcpy(S.map[ER_START_0 + RC_ESPRESSO_2X], "button.barista_select_double_espresso");
    strcpy(S.map[ER_START_0 + RC_LATTE], "button.barista_make_latte");
    strcpy(S.map[ER_POWER], "switch.nothing_here");
    CHECK(in_list("button.barista_select_double_espresso") && !in_list("button.barista_select_espresso_2x"));
    connect(reg, "ha_snapshot_machine.json");
    CHECK(M.rc_avail[RC_ESPRESSO_2X] && !M.rc_avail[RC_LATTE] && !M.can_power && M.can_stop);
    CHECK(roles_is_select(ER_START_0 + RC_ESPRESSO_2X) && !roles_is_select(ER_START_0 + RC_ESPRESSO));
    /* the Home tiles from settings: available ones, in that order */
    S.tiles[0] = DR_HOT_WATER; S.tiles[1] = DR_LATTE; S.tiles[2] = DR_ESPRESSO; S.tiles[3] = -1;
    connect(reg, "ha_snapshot_machine.json");
    CHECK(M.n_tiles == 2 && M.tiles[0] == DR_HOT_WATER && M.tiles[1] == DR_ESPRESSO);

    /* the web page's discovery JSON */
    char buf[4096];
    CHECK(BACKEND_HA.discovery_json && BACKEND_HA.discovery_json(buf, sizeof buf) > 0);
    cJSON *j = cJSON_Parse(buf), *it;
    CHECK(j != NULL);
    int n = 0, printer = 0;
    cJSON_ArrayForEach(it, cJSON_GetObjectItem(j, "entities")) {
        n++;
        const char *id = cJSON_GetObjectItem(it, "id")->valuestring;
        printer += !strncmp(id, "sensor.printer", 14);
        if (!strcmp(id, "button.barista_select_double_espresso")) {
            CHECK(!strcmp(cJSON_GetObjectItem(it, "name")->valuestring, "Double espresso"));
            CHECK(!strcmp(cJSON_GetObjectItem(it, "domain")->valuestring, "button"));
        }
    }
    CHECK(n == 9 && printer == 0); /* the machine's device */
    CHECK(cJSON_GetArraySize(cJSON_GetObjectItem(j, "roles")) == ER_COUNT);
    int seen = 0;
    cJSON_ArrayForEach(it, cJSON_GetObjectItem(j, "roles")) {
        const char *key = cJSON_GetObjectItem(it, "key")->valuestring;
        const char *cur = cJSON_GetObjectItem(it, "current")->valuestring;
        if (!strcmp(key, "status")) seen += !strcmp(cur, "sensor.barista_status") && !strcmp(cJSON_GetObjectItem(it, "domain")->valuestring, "sensor");
        if (!strcmp(key, "make_espresso")) seen += !strcmp(cur, "button.barista_make_espresso");
        if (!strcmp(key, "make_americano")) seen += !strcmp(cur, ""); /* HA has none */
        if (!strcmp(key, "select_espresso_2x")) seen += !strcmp(cur, "button.barista_select_double_espresso");
        if (!strcmp(key, "make_latte_macchiato")) seen += !strcmp(cur, "button.barista_make_latte"); /* mapped */
    }
    CHECK(seen == 5);
    cJSON_Delete(j);
    CHECK(BACKEND_HA.discovery_json(buf, 16) == 0 && buf[0] == 0); /* too small: nothing */
    cJSON_Delete(reg);
}

static void test_ha_send_drink(void)
{
    fresh();
    cJSON *reg = load("ha_registry.json");
    strcpy(S.map[ER_START_0 + RC_ESPRESSO_2X], "button.barista_select_double_espresso");
    connect(reg, "ha_snapshot_machine.json");
    stub_set_now_ms(s_now);
    sent_reset();
    /* a mapped select: button.press on it, then Play/Pause once the machine shows that selection */
    CHECK(coffee_send(&(coffee_cmd_t){CMD_DRINK, RC_ESPRESSO_2X}) && M.script_busy);
    CHECK(s_sent_n == 1 && strstr(s_sent, "\"domain\":\"button\"") && strstr(s_sent, "\"service\":\"press\"") &&
          strstr(s_sent, "\"entity_id\":\"button.barista_select_double_espresso\""));
    status("2x Espresso selected");
    CHECK(s_sent_n == 2 && strstr(s_sent, "\"entity_id\":\"button.barista_play_pause\""));
    status("Brewing 2x Espresso");
    status("Idle");
    CHECK(!M.script_busy);
    /* a make_ button: one press, no Play/Pause */
    sent_reset();
    CHECK(coffee_send(&(coffee_cmd_t){CMD_DRINK, RC_ESPRESSO}) && s_sent_n == 1 &&
          strstr(s_sent, "\"entity_id\":\"button.barista_make_espresso\""));
    status("Brewing Espresso");
    status("Idle");
    /* a drink HA has no button for is refused */
    sent_reset();
    CHECK(!coffee_send(&(coffee_cmd_t){CMD_DRINK, RC_LATTE}) && s_sent_n == 0);
    /* someone selects another drink at the machine meanwhile: no Play/Pause, the user is told */
    sent_reset();
    uint8_t alerts = M.alert_n;
    CHECK(coffee_send(&(coffee_cmd_t){CMD_DRINK, RC_ESPRESSO_2X}));
    status("Coffee selected");
    CHECK(s_sent_n == 1 && !M.script_busy && M.alert_n == alerts + 1 && strstr(M.alert, "Another drink"));
    status("Idle");
    cJSON_Delete(reg);
}

/* T1 review: controls turned off while a drink waits; Power while a press has not brewed yet */
static void test_ha_sequence_guards(void)
{
    fresh();
    cJSON *reg = load("ha_registry.json");
    connect(reg, "ha_snapshot_machine.json");
    status("Off");
    sent_reset();
    CHECK(coffee_send(&(coffee_cmd_t){CMD_DRINK, RC_COFFEE}) && s_sent_n == 1 && strstr(s_sent, "turn_on"));
    settings_set_controls(false);
    status("Idle");
    CHECK(s_sent_n == 1 && !M.script_busy && strstr(M.alert, "controls were turned off"));
    settings_set_controls(true);

    /* Power while the start was pressed but nothing brews: free at once, not after 30 s */
    sent_reset();
    CHECK(coffee_send(&(coffee_cmd_t){CMD_DRINK, RC_COFFEE}) && M.script_busy);
    CHECK(coffee_send(&(coffee_cmd_t){CMD_POWER, 0}) && strstr(s_sent, "turn_off") && !M.script_busy);
    status("Off");
    sent_reset();
    CHECK(coffee_send(&(coffee_cmd_t){CMD_DRINK, RC_COFFEE}) && strstr(s_sent, "turn_on")); /* not refused as busy */
    status("Idle");
    CHECK(strstr(s_sent, "button.barista_make_coffee"));
    /* the machine goes off by itself after a press: free too */
    status("Off");
    CHECK(!M.script_busy);

    /* the 1 s tick of the link's task times a drink out with no status change */
    status("Idle");
    sent_reset();
    strcpy(S.map[ER_START_0 + RC_ESPRESSO_2X], "button.barista_select_double_espresso");
    connect(reg, "ha_snapshot_machine.json");
    CHECK(coffee_send(&(coffee_cmd_t){CMD_DRINK, RC_ESPRESSO_2X}) && M.script_busy);
    advance(16000);
    coffee_on_second();
    CHECK(!M.script_busy && strstr(M.alert, "did not select"));
    cJSON_Delete(reg);
}

/* review: Play/Pause named select_play_pause, as in the component's examples */
static void test_ha_play_pause_alias(void)
{
    fresh();
    cJSON *reg = load("ha_registry_spp.json");
    connect(reg, "ha_snapshot_spp.json");
    CHECK(!strcmp(roles_prefix(), "brewer") && roles_play_pause_alias());
    CHECK(M.can_stop && M.can_power && M.rc_avail[RC_ESPRESSO_2X] && M.rc_avail[RC_ESPRESSO] && M.rc_avail[RC_COFFEE]);
    sent_reset();
    CHECK(coffee_send(&(coffee_cmd_t){CMD_DRINK, RC_ESPRESSO_2X}) && strstr(s_sent, "button.brewer_select_espresso_2x"));
    status("2x Espresso selected");
    CHECK(s_sent_n == 2 && strstr(s_sent, "\"entity_id\":\"button.brewer_select_play_pause\""));
    status("Brewing 2x Espresso");
    sent_reset();
    CHECK(coffee_send(&(coffee_cmd_t){CMD_STOP, 0}) && strstr(s_sent, "button.brewer_select_play_pause"));
    status("Idle");

    /* no registry: the mapped status gives the prefix, both names are asked for, the snapshot picks the one HA has */
    fresh();
    strcpy(S.map[ER_STATUS], "sensor.brewer_status");
    connect(NULL, "ha_snapshot_spp.json");
    CHECK(!strcmp(roles_prefix(), "brewer"));
    CHECK(in_list("button.brewer_play_pause") && in_list("button.brewer_select_play_pause"));
    CHECK(M.can_stop && roles_play_pause_alias());
    char id[96];
    CHECK(roles_entity_id(ER_PLAY_PAUSE, id, sizeof id) && !strcmp(id, "button.brewer_select_play_pause"));
    /* a machine with the plain name keeps it */
    fresh();
    connect(reg, "ha_snapshot_machine.json"); /* registry of brewer, snapshot of barista: nothing found */
    CHECK(!M.can_stop && !M.rc_avail[RC_ESPRESSO]);
    cJSON_Delete(reg);
    fresh();
    reg = load("ha_registry.json");
    connect(reg, "ha_snapshot_machine.json");
    CHECK(M.can_stop && !roles_play_pause_alias() && roles_entity_id(ER_PLAY_PAUSE, id, sizeof id) &&
          !strcmp(id, "button.barista_play_pause"));
    cJSON_Delete(reg);
}

/* review: the prefix when the registry is refused, too large or silent */
static void test_ha_fallback_prefix(void)
{
    fresh();
    strcpy(S.map[ER_STATUS], "sensor.barista_status");
    coffee_on_result(K_REGISTRY, NULL);
    CHECK(!strcmp(roles_prefix(), "barista") && in_list("button.barista_make_espresso"));
    connect(NULL, "ha_snapshot_machine.json");
    CHECK(M.rc_avail[RC_ESPRESSO] && M.can_power && M.can_stop && !strcmp(M.status, "Idle"));
    /* no mapping: the default */
    fresh();
    coffee_on_result(K_REGISTRY, NULL);
    CHECK(!strcmp(roles_prefix(), "coffee_machine") && in_list("button.coffee_machine_make_espresso"));
    /* found on one connection, refused on the next: kept */
    cJSON *reg = load("ha_registry.json");
    coffee_on_result(K_REGISTRY, reg);
    coffee_on_result(K_REGISTRY, NULL);
    CHECK(!strcmp(roles_prefix(), "barista"));
    /* a mapped status not named *_status: the prefix stays, the web list is the status entity's device */
    fresh();
    strcpy(S.map[ER_STATUS], "sensor.barista_water_level");
    coffee_on_result(K_REGISTRY, reg);
    CHECK(!strcmp(roles_prefix(), "coffee_machine"));
    char buf[4096];
    CHECK(BACKEND_HA.discovery_json(buf, sizeof buf) > 0);
    cJSON *j = cJSON_Parse(buf);
    CHECK(j && cJSON_GetArraySize(cJSON_GetObjectItem(j, "entities")) == 9);
    cJSON_Delete(j);
    cJSON_Delete(reg);
}

/* review: ten *_status sensors of other devices before the machine; two machines of equal score */
static void test_ha_decoys(void)
{
    fresh();
    cJSON *reg = load("ha_registry_decoys.json");
    coffee_on_result(K_REGISTRY, reg);
    CHECK(!strcmp(roles_prefix(), "omega")); /* not a decoy, and the esphome one of the two machines */
    CHECK(in_list("button.omega_make_espresso"));
    cJSON_Delete(reg);
}

int main(int argc, char **argv)
{
    if (argc > 1) s_dir = argv[1];
    stub_set_now_ms(s_now);
    test_ha_no_package();
    test_ha_discovery();
    test_ha_send_drink();
    test_ha_sequence_guards();
    test_ha_play_pause_alias();
    test_ha_fallback_prefix();
    test_ha_decoys();
    printf("test_ha: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
