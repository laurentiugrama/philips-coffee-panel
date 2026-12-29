/* Host tests for the Home Assistant contract (coffee_parse.c, hub_coffee.c) on synthetic fixtures (gen_fixtures.py). */
#include <math.h>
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

/* fake link: hub_ha_call keeps the last message as text, and every message since sent_reset in s_all */
static bool s_link_ok = true;
static char s_sent[2048], s_all[8192];
static int s_sent_kind = -1, s_sent_n;
int hub_ha_call(cJSON *msg, int kind)
{
    int r = -1;
    if (s_link_ok) {
        char *t = cJSON_PrintUnformatted(msg);
        snprintf(s_sent, sizeof s_sent, "%s", t);
        size_t n = strlen(s_all);
        snprintf(s_all + n, sizeof s_all - n, "%s\n", t);
        free(t);
        s_sent_kind = kind;
        s_sent_n++;
        r = 1;
    }
    cJSON_Delete(msg);
    return r;
}
static void sent_reset(void) { s_sent[0] = s_all[0] = 0; s_sent_kind = -1; s_sent_n = 0; }

static cJSON *load(const char *name)
{
    char path[160];
    snprintf(path, sizeof path, "%s/%s", getenv("FIXTURES") ? getenv("FIXTURES") : "test/host", name);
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

static void test_snapshot_and_change(void)
{
    model_init();
    cJSON *snap = load("subscribe_snapshot.json"), *chg = load("subscribe_change.json");
    cJSON *list = coffee_entity_list();
    CHECK(cJSON_GetArraySize(list) == ER_COUNT + 1 + 25); /* the machine roles (Play/Pause under both names), then the package */
    CHECK(!strcmp(cJSON_GetArrayItem(list, 0)->valuestring, "sensor.coffee_machine_status"));
    cJSON_Delete(list);

    CHECK(!coffee_has_package() && !BACKEND_HA.has_history());
    coffee_on_link(true);
    coffee_on_event(snap);
    CHECK(M.snapshot && M.link_up && coffee_has_package() && !strcmp(BACKEND_HA.name, "ha"));
    CHECK(!strcmp(M.status, "Off"));
    CHECK(M.status_changed > 1.7e9);
    CHECK(M.month[DR_ESPRESSO] == 49 && M.month[DR_COFFEE] == 22 && M.month[DR_CAPPUCCINO] == 25 && M.month[DR_HOT_WATER] == 0);
    CHECK(M.month[DR_AMERICANO] == 3 && M.month[DR_LATTE] == 0 && M.today[DR_LATTE] == 0); /* "unknown" before the first brew */
    CHECK(M.total[DR_ESPRESSO] == 49 && M.total_changed[DR_ESPRESSO] > 1.7e9 && M.total[DR_AMERICANO] == 3);
    CHECK(M.cups_total == 99.0);
    CHECK(M.maint[MT_GREASE].logged && M.maint[MT_GREASE].last_ts == 1796421600 && M.maint[MT_GREASE].cups_at == 73);
    CHECK(M.maint[MT_DESCALE].logged && M.maint[MT_DESCALE].last_ts == 1797333993);
    CHECK(M.maint[MT_AQUACLEAN].cups_at == 0);
    CHECK(!M.script_busy);

    coffee_on_event(chg);
    CHECK(!strcmp(M.status, "Brewing Coffee"));
    CHECK(M.status_changed == 1797608033.624625);
    CHECK(M.today[DR_COFFEE] == 0);

    /* today via a diff, unknown entities, malformed values; "unknown" / "unavailable" counts read as 0 */
    event("{\"c\":{\"sensor.coffee_panel_coffee_today\":{\"+\":{\"s\":\"1\",\"lc\":1797640000.0}},"
          "\"sensor.other\":{\"+\":{\"s\":\"9\"}}}}");
    CHECK(M.today[DR_COFFEE] == 1);
    event("{\"c\":{\"sensor.coffee_panel_cups_total\":{\"+\":{\"s\":\"x1\"}},\"sensor.coffee_panel_coffee_today\":{\"+\":{\"s\":\"\"}}}}");
    CHECK(M.today[DR_COFFEE] == 1 && M.cups_total == 99.0);
    event("{\"a\":{\"sensor.nope\":{\"s\":\"5\"}},\"c\":{\"sensor.coffee_panel_coffee_today\":{\"-\":{}}}}");
    CHECK(M.today[DR_COFFEE] == 1);
    event("{\"c\":{\"sensor.coffee_panel_coffee_today\":{\"+\":{\"s\":\"unavailable\"}}}}");
    CHECK(M.today[DR_COFFEE] == 0);
    event("{\"c\":{\"sensor.coffee_panel_latte_macchiato_month\":{\"+\":{\"s\":\"2\"}},"
          "\"counter.coffee_panel_latte_macchiato_total\":{\"+\":{\"s\":\"7\",\"lc\":1797650000.0}}}}");
    CHECK(M.month[DR_LATTE] == 2 && M.total[DR_LATTE] == 7 && M.total_changed[DR_LATTE] == 1797650000.0);

    /* the last drink's time: the blueprint's input_datetime, not a counter's last change (an HA restart moves it) */
    CHECK(M.last_drink_ts == 0);
    event("{\"a\":{\"input_datetime.coffee_panel_last_counted_at\":{\"s\":\"2026-12-28 09:00:00\","
          "\"a\":{\"has_date\":true,\"has_time\":true,\"timestamp\":1797649000.0}}}}");
    CHECK(M.last_drink_ts == 1797649000.0);
    event("{\"c\":{\"input_datetime.coffee_panel_last_counted_at\":{\"+\":{\"a\":{\"+\":{\"timestamp\":1797650001.0}}}}}}");
    CHECK(M.last_drink_ts == 1797650001.0);
    event("{\"c\":{\"input_datetime.coffee_panel_last_counted_at\":{\"+\":{\"a\":{\"+\":{\"timestamp\":0}}}}}}");
    CHECK(M.last_drink_ts == 1797650001.0); /* never counted yet: kept */

    /* the status follows the machine prefix */
    roles_set_prefix("barista");
    event("{\"c\":{\"sensor.coffee_machine_status\":{\"+\":{\"s\":\"Idle\"}},\"sensor.barista_status\":{\"+\":{\"s\":\"Cleaning\"}}}}");
    CHECK(!strcmp(M.status, "Cleaning"));
    roles_set_prefix("coffee_machine");

    /* input_datetime: attributes arrive alone in a diff; 2000-01-01 and a pre-2020 timestamp are not logged */
    event("{\"c\":{\"input_datetime.coffee_panel_aquaclean_last\":{\"+\":{\"a\":{\"+\":{\"year\":2000,\"timestamp\":946684800.0}}}}}}");
    CHECK(!M.maint[MT_AQUACLEAN].logged);
    event("{\"c\":{\"input_datetime.coffee_panel_aquaclean_last\":{\"+\":{\"a\":{\"+\":{\"year\":2026,\"timestamp\":1796421600.0}}}}}}");
    CHECK(M.maint[MT_AQUACLEAN].logged && M.maint[MT_AQUACLEAN].last_ts == 1796421600);
    event("{\"c\":{\"input_datetime.coffee_panel_aquaclean_last\":{\"+\":{\"a\":{\"+\":{\"year\":2026,\"timestamp\":100.0}}}}}}");
    CHECK(!M.maint[MT_AQUACLEAN].logged);

    coffee_on_link(false);
    CHECK(!M.link_up);
    cJSON_Delete(snap); cJSON_Delete(chg);
}

static const char *str(const cJSON *o, const char *a, const char *b)
{
    const cJSON *x = cJSON_GetObjectItem(o, a);
    if (b) x = cJSON_GetObjectItem(x, b);
    return cJSON_IsString(x) ? x->valuestring : "";
}

/* the machine's status sensor changes, as HA reports it */
static void status(const char *st)
{
    char b[160];
    snprintf(b, sizeof b, "{\"c\":{\"sensor.coffee_machine_status\":{\"+\":{\"s\":\"%s\"}}}}", st);
    event(b);
}

static void test_send(void)
{
    model_init();
    sent_reset();
    s_link_ok = true;
    hub_coffee_start();
    CHECK(backend_current() == &BACKEND_HA);
    M.link_up = true;
    strcpy(M.status, "Idle");

    /* a drink: the machine's own button */
    CHECK(coffee_send(&(coffee_cmd_t){CMD_DRINK, RC_COFFEE}));
    CHECK(s_sent_n == 1 && s_sent_kind == K_CALL);
    cJSON *m = cJSON_Parse(s_sent);
    CHECK(!strcmp(str(m, "type", NULL), "call_service") && !strcmp(str(m, "domain", NULL), "button") &&
          !strcmp(str(m, "service", NULL), "press") && !strcmp(str(m, "target", "entity_id"), "button.coffee_machine_make_coffee"));
    cJSON_Delete(m);
    status("Brewing Coffee");
    status("Idle");
    /* a 2x drink: off until mapped; mapped, select it, then Play/Pause once the machine shows the selection */
    sent_reset();
    CHECK(!M.rc_avail[RC_COFFEE_2X] && !coffee_send(&(coffee_cmd_t){CMD_DRINK, RC_ESPRESSO_2X}) && s_sent_n == 0);
    M.rc_avail[RC_ESPRESSO_2X] = true;
    CHECK(coffee_send(&(coffee_cmd_t){CMD_DRINK, RC_ESPRESSO_2X}));
    CHECK(s_sent_n == 1 && strstr(s_sent, "\"entity_id\":\"button.coffee_machine_select_espresso_2x\"") && M.script_busy);
    status("2x Espresso selected");
    CHECK(s_sent_n == 2 && strstr(s_all, "button.coffee_machine_select_espresso_2x\"}}\n") &&
          strstr(s_sent, "\"entity_id\":\"button.coffee_machine_play_pause\""));
    status("Brewing 2x Espresso");
    status("Idle");
    CHECK(!M.script_busy);
    /* a drink the machine does not have is refused */
    sent_reset();
    M.rc_avail[RC_LATTE] = false;
    CHECK(!coffee_send(&(coffee_cmd_t){CMD_DRINK, RC_LATTE}) && s_sent_n == 0);
    M.rc_avail[RC_LATTE] = true;
    CHECK(coffee_send(&(coffee_cmd_t){CMD_DRINK, RC_LATTE}) && strstr(s_sent, "button.coffee_machine_make_latte_macchiato"));
    status("Brewing Latte Macchiato");
    status("Idle");
    CHECK(!demo_caps(4) && !M.rc_avail[RC_COFFEE_2X]); /* not on the live machine */

    /* power: the confirmed target (1 on, 0 off), and only when the machine is not there yet */
    sent_reset();
    strcpy(M.status, "Off");
    CHECK(coffee_send(&(coffee_cmd_t){CMD_POWER, 1}));
    CHECK(strstr(s_sent, "\"domain\":\"switch\"") && strstr(s_sent, "\"service\":\"turn_on\"") &&
          strstr(s_sent, "\"entity_id\":\"switch.coffee_machine_power\""));
    sent_reset();
    CHECK(!coffee_send(&(coffee_cmd_t){CMD_POWER, 0}) && s_sent_n == 0); /* "Turn off" confirmed, the machine is Off */
    strcpy(M.status, "Idle");
    CHECK(!coffee_send(&(coffee_cmd_t){CMD_POWER, 1}) && s_sent_n == 0); /* "Turn on" confirmed, it woke up meanwhile */
    CHECK(coffee_send(&(coffee_cmd_t){CMD_POWER, 0}) && strstr(s_sent, "\"service\":\"turn_off\""));
    M.can_power = false;
    sent_reset();
    CHECK(!coffee_send(&(coffee_cmd_t){CMD_POWER, 0}) && s_sent_n == 0);
    M.can_power = true;

    /* maintenance done: the cup count for grease and AquaClean, then the package's date */
    sent_reset();
    M.cups_total = 321;
    CHECK(coffee_send(&(coffee_cmd_t){CMD_MAINT_DONE, MT_GREASE}));
    CHECK(s_sent_n == 2 && strstr(s_all, "\"input_number.coffee_panel_grease_cups\"") && strstr(s_all, "\"value\":321") &&
          strstr(s_sent, "\"input_datetime.coffee_panel_grease_last\""));
    sent_reset();
    CHECK(coffee_send(&(coffee_cmd_t){CMD_MAINT_DONE, MT_DESCALE}));
    CHECK(s_sent_n == 1 && strstr(s_sent, "\"service\":\"set_datetime\"") &&
          strstr(s_sent, "\"input_datetime.coffee_panel_descale_last\"") && strstr(s_sent, "\"timestamp\":"));

    /* stop: only while brewing */
    sent_reset();
    strcpy(M.status, "Coffee selected");
    CHECK(!coffee_send(&(coffee_cmd_t){CMD_STOP, 0}) && s_sent_n == 0);
    strcpy(M.status, "Brewing Coffee");
    CHECK(coffee_send(&(coffee_cmd_t){CMD_STOP, 0}));
    CHECK(strstr(s_sent, "\"domain\":\"button\"") && strstr(s_sent, "\"service\":\"press\"") &&
          strstr(s_sent, "\"entity_id\":\"button.coffee_machine_play_pause\""));
    sent_reset();
    strcpy(M.status, "Making Hot Water");
    CHECK(coffee_send(&(coffee_cmd_t){CMD_STOP, 0}));
    sent_reset();
    strcpy(M.status, "Making Steam");
    CHECK(!coffee_send(&(coffee_cmd_t){CMD_STOP, 0}) && s_sent_n == 0);
    strcpy(M.status, "Brewing Coffee");
    M.can_stop = false;
    CHECK(!coffee_send(&(coffee_cmd_t){CMD_STOP, 0}) && s_sent_n == 0);
    M.can_stop = true;

    /* controls off: only chart fetches go out */
    sent_reset();
    strcpy(M.status, "Idle");
    S.controls = false;
    CHECK(!coffee_send(&(coffee_cmd_t){CMD_DRINK, RC_ESPRESSO}) && !coffee_send(&(coffee_cmd_t){CMD_POWER, 0}) &&
          !coffee_send(&(coffee_cmd_t){CMD_MAINT_DONE, MT_GREASE}) && s_sent_n == 0);
    strcpy(M.status, "Brewing Coffee");
    CHECK(!coffee_send(&(coffee_cmd_t){CMD_STOP, 0}) && s_sent_n == 0);
    strcpy(M.status, "Idle");
    CHECK(coffee_send(&(coffee_cmd_t){CMD_FETCH_CHART, PER_7D}) && s_sent_kind == K_STATS_7D);
    S.controls = true;

    /* link down: refused, nothing captured, nothing queued */
    sent_reset();
    s_link_ok = false;
    CHECK(!coffee_send(&(coffee_cmd_t){CMD_DRINK, RC_ESPRESSO}) && s_sent_n == 0);
    s_link_ok = true;
    M.link_up = false;
    CHECK(!coffee_send(&(coffee_cmd_t){CMD_DRINK, RC_ESPRESSO}) && !coffee_send(&(coffee_cmd_t){CMD_POWER, 0}) && s_sent_n == 0);
    M.link_up = true;
    CHECK(!coffee_send(&(coffee_cmd_t){CMD_DRINK, RC_COUNT}) && s_sent_n == 0);

    /* chart request: months and days, the package's total sensors */
    sent_reset();
    CHECK(coffee_send(&(coffee_cmd_t){CMD_FETCH_CHART, PER_12M}));
    CHECK(s_sent_kind == K_STATS_12M && strstr(s_sent, "\"period\":\"month\"") && strstr(s_sent, "\"types\":[\"change\"]"));
    CHECK(strstr(s_sent, "\"sensor.coffee_panel_latte_macchiato_total\"") && strstr(s_sent, "\"sensor.coffee_panel_espresso_total\""));
    CHECK(coffee_send(&(coffee_cmd_t){CMD_FETCH_CHART, PER_30D}) && s_sent_kind == K_STATS_30D && strstr(s_sent, "\"period\":\"day\""));
}

/* one drink at a time, and a drink from Off: power on, wait for Idle, then the drink */
static void test_sequence(void)
{
    model_init();
    sent_reset();
    s_link_ok = true;
    hub_coffee_start();
    M.link_up = true;
    M.chart[PER_7D].valid = true; /* no chart fetch among the messages counted here */
    status_view_t sv;
    const char *why;

    /* busy from the press until the brew ends; a second drink is refused meanwhile */
    stub_set_now_ms(1000000);
    status("Idle");
    CHECK(coffee_send(&(coffee_cmd_t){CMD_DRINK, RC_ESPRESSO}) && s_sent_n == 1 && M.script_busy);
    CHECK(!coffee_send(&(coffee_cmd_t){CMD_DRINK, RC_COFFEE}) && s_sent_n == 1);
    status_view(M.status, M.link_up, &sv);
    CHECK(drink_guard(&sv, M.script_busy, &why) == G_BUSY);
    stub_set_now_ms(1000000 + 40000);
    status("Brewing Espresso"); /* brewing longer than 30 s: still busy */
    hub_coffee_tick();
    CHECK(M.script_busy);
    status("Idle");
    CHECK(!M.script_busy);
    CHECK(coffee_send(&(coffee_cmd_t){CMD_DRINK, RC_COFFEE}) && s_sent_n == 2 && M.script_busy);

    /* no Brewing within 30 s of the press: free again, no message */
    uint8_t alerts = M.alert_n;
    stub_set_now_ms(1000000 + 40000 + 29000);
    hub_coffee_tick();
    CHECK(M.script_busy);
    stub_set_now_ms(1000000 + 40000 + 30000);
    hub_coffee_tick();
    CHECK(!M.script_busy && M.alert_n == alerts);

    /* from Off: power on, nothing pressed while heating, the drink once Idle */
    sent_reset();
    stub_set_now_ms(2000000);
    status("Off");
    CHECK(coffee_send(&(coffee_cmd_t){CMD_DRINK, RC_CAPPUCCINO}) && M.script_busy);
    CHECK(s_sent_n == 1 && strstr(s_sent, "\"service\":\"turn_on\"") && strstr(s_sent, "switch.coffee_machine_power"));
    CHECK(!coffee_send(&(coffee_cmd_t){CMD_DRINK, RC_COFFEE}) && s_sent_n == 1);
    status("Preparing");
    stub_set_now_ms(2000000 + 60000);
    hub_coffee_tick();
    CHECK(s_sent_n == 1 && M.script_busy);
    status("Idle");
    CHECK(s_sent_n == 2 && strstr(s_sent, "\"entity_id\":\"button.coffee_machine_make_cappuccino\"") && M.script_busy);
    status("Brewing Cappuccino");
    status("Idle");
    CHECK(!M.script_busy && M.alert_n == alerts);

    /* from Off, not ready in 120 s: dropped with a message, nothing pressed */
    sent_reset();
    stub_set_now_ms(3000000);
    status("Off");
    CHECK(coffee_send(&(coffee_cmd_t){CMD_DRINK, RC_COFFEE}) && s_sent_n == 1);
    status("Preparing");
    stub_set_now_ms(3000000 + 119000);
    hub_coffee_tick();
    CHECK(M.script_busy && M.alert_n == alerts);
    stub_set_now_ms(3000000 + 120000);
    hub_coffee_tick();
    CHECK(!M.script_busy && M.alert_n == (uint8_t)(alerts + 1) && strstr(M.alert, "2 minutes"));
    status("Idle");
    CHECK(s_sent_n == 1); /* the dropped drink is not pressed later */

    /* from Off, a problem while heating: dropped with the machine's words */
    sent_reset();
    status("Off");
    CHECK(coffee_send(&(coffee_cmd_t){CMD_DRINK, RC_COFFEE}));
    status("Water empty");
    CHECK(!M.script_busy && M.alert_n == (uint8_t)(alerts + 2) && strstr(M.alert, "Water tank empty"));

    /* from Off, power pressed again while heating: the drink is dropped */
    sent_reset();
    status("Off");
    CHECK(coffee_send(&(coffee_cmd_t){CMD_DRINK, RC_COFFEE}));
    status("Preparing");
    CHECK(coffee_send(&(coffee_cmd_t){CMD_POWER, 0}) && !M.script_busy);
    status("Idle");
    CHECK(s_sent_n == 2 && strstr(s_sent, "turn_off"));

    /* from Off on a machine without a power switch: refused */
    sent_reset();
    status("Off");
    M.can_power = false;
    CHECK(!coffee_send(&(coffee_cmd_t){CMD_DRINK, RC_COFFEE}) && s_sent_n == 0 && !M.script_busy);
    M.can_power = true;

    /* the link drops while heating: dropped with a message */
    CHECK(coffee_send(&(coffee_cmd_t){CMD_DRINK, RC_COFFEE}) && M.script_busy);
    coffee_on_link(false);
    CHECK(!M.script_busy && strstr(M.alert, "connection"));
    coffee_on_link(true);
}

void settings_test_lock(bool locked); /* settings.c, host only: as if built with CONTROLS=0 */

/* S.controls: CONTROLS=0 is a lock (stored value and setters overruled); otherwise the stored value wins */
static void test_settings(void)
{
    settings_t s;
    const uint8_t on[2] = {50, 1}, off[2] = {60, 0}, odd[2] = {70, 2}, old[1] = {80};
    uint8_t longer[sizeof(settings_t) + 8] = {90, 1};

    settings_test_lock(false);
    s = (settings_t){.bright = 1, .controls = true};
    CHECK(settings_apply_blob(&s, off, sizeof off) && s.bright == 60 && !s.controls);  /* stored off wins */
    s = (settings_t){.bright = 1, .controls = false};
    CHECK(settings_apply_blob(&s, on, sizeof on) && s.bright == 50 && s.controls);     /* stored on wins */
    CHECK(settings_apply_blob(&s, odd, sizeof odd) && s.controls == true);             /* 2: on, as a real bool */
    s = (settings_t){.bright = 1, .controls = true};
    CHECK(settings_apply_blob(&s, old, sizeof old) && s.bright == 80 && s.controls);   /* older blob: default */
    s = (settings_t){.bright = 1, .controls = false};
    CHECK(settings_apply_blob(&s, old, sizeof old) && !s.controls);
    s = (settings_t){.bright = 1, .controls = true};
    CHECK(!settings_apply_blob(&s, longer, sizeof longer) && s.bright == 1 && s.controls); /* newer blob: ignored */
    settings_set_controls(true);
    CHECK(S.controls && !settings_controls_locked());

    settings_test_lock(true);
    s = (settings_t){.bright = 1, .controls = true};
    CHECK(settings_apply_blob(&s, on, sizeof on) && s.bright == 50 && !s.controls);    /* stored on: forced off */
    s = (settings_t){.bright = 1, .controls = true};
    CHECK(settings_apply_blob(&s, old, sizeof old) && !s.controls);
    CHECK(!settings_apply_blob(&s, longer, sizeof longer) && !s.controls);
    settings_set_controls(true);
    CHECK(!S.controls && settings_controls_locked());

    /* locked: nothing but chart fetches reaches the machine, even if S.controls is written directly */
    model_init();
    sent_reset();
    s_link_ok = true;
    hub_coffee_start();
    M.link_up = true;
    M.chart[PER_7D].valid = true;
    status("Idle");
    S.controls = true;
    CHECK(!coffee_send(&(coffee_cmd_t){CMD_DRINK, RC_ESPRESSO}) && !coffee_send(&(coffee_cmd_t){CMD_POWER, 0}) &&
          !coffee_send(&(coffee_cmd_t){CMD_MAINT_DONE, MT_GREASE}) && s_sent_n == 0 && !M.script_busy);
    CHECK(coffee_send(&(coffee_cmd_t){CMD_FETCH_CHART, PER_7D}) && s_sent_kind == K_STATS_7D);
    /* Stop while brewing: refused by the lock, not by "not brewing" */
    sent_reset();
    status("Brewing Coffee");
    S.controls = true;
    CHECK(!coffee_send(&(coffee_cmd_t){CMD_STOP, 0}) && s_sent_n == 0);
    status("Idle");

    settings_test_lock(false);
    settings_set_controls(true);
    CHECK(S.controls);
}

static void test_chart_and_clock(void)
{
    model_init();
    sent_reset();
    s_link_ok = true;
    backend_select(&BACKEND_HA);
    M.link_up = true;
    cJSON *st = load("stats_7d.json");
    /* the fixture's days, moved so that its last row is yesterday (whole days, so local midnights stay midnights) */
    double last = 0;
    const cJSON *rows, *row;
    cJSON_ArrayForEach(rows, st) cJSON_ArrayForEach(row, rows) {
        double v = cJSON_GetObjectItem(row, "start")->valuedouble;
        if (v > last) last = v;
    }
    time_t now = time(NULL);
    struct tm y;
    localtime_r(&now, &y);
    y.tm_mday -= 1; y.tm_hour = y.tm_min = y.tm_sec = 0; y.tm_isdst = -1;
    double shift = floor(((double)mktime(&y) * 1000.0 - last) / 86400000.0 + 0.5) * 86400000.0;
    cJSON_ArrayForEach(rows, st) cJSON_ArrayForEach(row, rows) {
        cJSON *start = cJSON_GetObjectItem(row, "start");
        cJSON_SetNumberValue(start, start->valuedouble + shift);
    }
    coffee_on_result(K_STATS_7D, st);
    CHECK(M.chart[PER_7D].valid && M.chart[PER_7D].n == 7);
    int tot = 0;
    for (int i = 0; i < 6; i++) for (int d = 0; d < DR_COUNT; d++) tot += M.chart[PER_7D].v[i][d];
    CHECK(tot > 0);
    coffee_on_result(K_STATS_30D, NULL);   /* refused: left alone */
    CHECK(!M.chart[PER_30D].valid);
    cJSON_Delete(st);

    /* live count follows the model */
    M.today[DR_COFFEE] = 0;
    event("{\"c\":{\"sensor.coffee_panel_coffee_today\":{\"+\":{\"s\":\"3\"}}}}");
    CHECK(M.chart[PER_7D].v[6][DR_COFFEE] == 3);

    /* link up with an empty chart asks for the 7-day chart once */
    memset(&M.chart, 0, sizeof M.chart);
    sent_reset();
    coffee_on_link(true);
    CHECK(s_sent_n == 1 && s_sent_kind == K_STATS_7D);
}

int main(void)
{
    setenv("TZ", "EET-2EEST,M3.5.0/3,M10.5.0/4", 1);
    tzset();
    test_snapshot_and_change();
    test_send();
    test_sequence();
    test_settings();
    test_chart_and_clock();
    if (fails) { printf("%d of %d checks failed\n", fails, checks); return 1; }
    printf("parse: all tests passed (%d checks)\n", checks);
    return 0;
}
