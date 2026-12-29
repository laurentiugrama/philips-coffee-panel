/* Host tests for the coffee model logic. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "backend.h"
#include "coffee.h"
#include "roles.h"
#include "settings.h"

void stub_set_now_ms(int64_t ms);
void demo_tick_host(void);
void settings_test_lock(bool locked); /* settings.c, host only: as if built with CONTROLS=0 */

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static time_t local_time(int y, int mo, int d, int h)
{
    struct tm t = {.tm_year = y - 1900, .tm_mon = mo - 1, .tm_mday = d, .tm_hour = h, .tm_isdst = -1};
    return mktime(&t);
}

static void test_status(void)
{
    status_view_t v;
    status_view("Idle", true, &v);              CHECK(v.st == MS_IDLE && !strcmp(v.text, "Ready") && v.dot == DOT_GREEN);
    status_view("Off", true, &v);               CHECK(v.st == MS_OFF && !strcmp(v.text, "Off") && v.dot == DOT_GREY);
    status_view("Cleaning", true, &v);          CHECK(v.st == MS_RINSING && !strcmp(v.text, "Rinsing") && v.pulse);
    status_view("Preparing", true, &v);         CHECK(v.st == MS_HEATING && !strcmp(v.text, "Heating up") && v.pulse);
    status_view("Brewing 2x Espresso", true, &v); CHECK(v.st == MS_BREWING && v.recipe == RC_ESPRESSO_2X && !strcmp(v.text, "2× espresso…") && v.pulse);
    status_view("Hot water selected", true, &v); CHECK(v.st == MS_SELECTED && v.recipe == RC_HOT_WATER && !strcmp(v.text, "Hot water selected"));
    status_view("Making Hot Water", true, &v);  CHECK(v.recipe == RC_HOT_WATER && !strcmp(v.text, "Hot water…"));
    status_view("Water empty", true, &v);       CHECK(v.st == MS_PROBLEM && v.red_text && !strcmp(v.text, "Water tank empty"));
    status_view("Waste container warning", true, &v); CHECK(v.st == MS_PROBLEM && !strcmp(v.text, "Empty the grounds"));
    status_view("Error", true, &v);             CHECK(!strcmp(v.text, "Error") && v.dot == DOT_RED);
    status_view("Internal Error", true, &v);    CHECK(!strcmp(v.text, "Internal error"));
    status_view("Idle", false, &v);             CHECK(v.st == MS_OFFLINE && !strcmp(v.text, "Offline"));
    status_view("unavailable", true, &v);       CHECK(v.st == MS_OFFLINE);
    status_view("unknown", true, &v);           CHECK(v.st == MS_OFFLINE);
    /* statuses the panel was not designed for */
    status_view("Americano selected", true, &v); CHECK(v.st == MS_SELECTED && v.recipe == RC_AMERICANO && !strcmp(v.text, "Americano selected"));
    status_view("Latte Macchiato selected", true, &v); CHECK(v.st == MS_SELECTED && v.recipe == RC_LATTE && !strcmp(v.text, "Latte macchiato selected"));
    status_view("Brewing Cappuccino", true, &v); CHECK(v.st == MS_BREWING && v.recipe == RC_CAPPUCCINO);
    status_view("Brewing 2x Coffee", true, &v); CHECK(v.st == MS_BREWING && v.recipe == RC_COFFEE_2X);
    status_view("Making Steam", true, &v);      CHECK(v.st == MS_BREWING && v.recipe == RC_NONE && !strcmp(v.text, "Steam…"));
    status_view("Pre-ground Espresso selected", true, &v); CHECK(v.st == MS_SELECTED && v.recipe == RC_NONE);
    status_view("Coffee programming mode selected", true, &v); CHECK(v.st == MS_SELECTED && v.recipe == RC_NONE && strlen(v.text) < sizeof v.text);
    status_view("", true, &v);                  CHECK(v.st == MS_OFFLINE);
    status_view(NULL, true, &v);                CHECK(v.st == MS_OFFLINE);
    status_view("Some brand new state the firmware invented, quite long", true, &v);
    CHECK(v.st == MS_PROBLEM && strlen(v.text) < sizeof v.text);
}

static void test_status_americano(void)
{
    status_view_t v;
    status_view("Brewing Americano", true, &v);
    CHECK(v.st == MS_BREWING && v.recipe == RC_AMERICANO && !strcmp(v.text, "Americano…"));
}

static void test_status_latte(void)
{
    status_view_t v;
    status_view("Brewing Latte Macchiato", true, &v);
    CHECK(v.st == MS_BREWING && v.recipe == RC_LATTE && !strcmp(v.text, "Latte macchiato…"));
    CHECK(recipe_drink(RC_LATTE) == DR_LATTE && recipe_drink(RC_AMERICANO) == DR_AMERICANO);
}

static void test_recipe_keys(void)
{
    CHECK(!strcmp(RECIPE_KEY[RC_LATTE], "latte_macchiato"));
    static const char *const K[RC_COUNT] = {"espresso", "espresso_2x", "coffee", "coffee_2x", "americano",
                                            "cappuccino", "latte_macchiato", "hot_water"};
    for (int r = 0; r < RC_COUNT; r++) CHECK(!strcmp(RECIPE_KEY[r], K[r]));
    CHECK(!strcmp(DRINK_KEY[DR_LATTE], "latte_macchiato") && !strcmp(DRINK_KEY[DR_HOT_WATER], "hot_water"));
    CHECK(drink_recipe(DR_ESPRESSO, true) == RC_ESPRESSO_2X && drink_recipe(DR_CAPPUCCINO, true) == RC_NONE);
    CHECK(drink_recipe(DR_LATTE, false) == RC_LATTE && drink_recipe((drink_t)DR_COUNT, false) == RC_NONE);
}

static void test_roles_default(void)
{
    char b[96];
    CHECK(!strcmp(roles_default_object_id(ER_START_0 + RC_ESPRESSO_2X), "select_espresso_2x"));
    CHECK(!strcmp(roles_default_object_id(ER_STATUS), "status"));
    CHECK(!strcmp(roles_default_object_id(ER_POWER), "power") && !strcmp(roles_default_object_id(ER_PLAY_PAUSE), "play_pause"));
    CHECK(!strcmp(roles_default_object_id(ER_START_0 + RC_ESPRESSO), "make_espresso"));
    CHECK(!strcmp(roles_default_object_id(ER_START_0 + RC_LATTE), "make_latte_macchiato"));
    CHECK(roles_default_object_id((erole_t)ER_COUNT) == NULL && roles_default_object_id((erole_t)-1) == NULL);
    CHECK(roles_match_object_id(ER_PLAY_PAUSE, "play_pause") && roles_match_object_id(ER_PLAY_PAUSE, "select_play_pause"));
    CHECK(!roles_match_object_id(ER_POWER, "select_play_pause") && !roles_match_object_id(ER_STATUS, NULL));
    CHECK(roles_is_select(ER_START_0 + RC_COFFEE_2X) && !roles_is_select(ER_START_0 + RC_COFFEE) && !roles_is_select(ER_PLAY_PAUSE));
    /* one select rule for both backends: unprefixed (direct) or prefixed (HA) object ids */
    CHECK(roles_id_is_select("select_espresso_2x") && roles_id_is_select("barista_select_coffee_2x"));
    CHECK(!roles_id_is_select("make_espresso_2x") && !roles_id_is_select("selected") && !roles_id_is_select(NULL));
    CHECK(roles_entity_id(ER_STATUS, b, sizeof b) && !strcmp(b, "sensor.coffee_machine_status"));
    CHECK(roles_entity_id(ER_POWER, b, sizeof b) && !strcmp(b, "switch.coffee_machine_power"));
    roles_set_prefix("barista");
    CHECK(roles_entity_id(ER_START_0 + RC_HOT_WATER, b, sizeof b) && !strcmp(b, "button.barista_make_hot_water"));
    roles_set_prefix("");
    CHECK(roles_entity_id(ER_PLAY_PAUSE, b, sizeof b) && !strcmp(b, "button.play_pause"));
    CHECK(!roles_entity_id(ER_PLAY_PAUSE, b, 8) && b[0] == 0);
    roles_set_prefix("coffee_machine");
}

static void test_caps_default_tiles(void)
{
    model_init();
    CHECK(M.n_tiles == 4 && M.tiles[0] == DR_ESPRESSO && M.tiles[1] == DR_COFFEE && M.tiles[2] == DR_CAPPUCCINO &&
          M.tiles[3] == DR_HOT_WATER && M.rc_avail[RC_ESPRESSO_2X] && M.can_power && M.can_stop);
    memset(M.rc_avail, 0, sizeof M.rc_avail);
    M.rc_avail[RC_ESPRESSO] = M.rc_avail[RC_COFFEE] = M.rc_avail[RC_HOT_WATER] = true;
    caps_default_tiles();
    CHECK(M.n_tiles == 3 && M.tiles[0] == DR_ESPRESSO && M.tiles[1] == DR_COFFEE && M.tiles[2] == DR_HOT_WATER && M.tiles[3] == -1);
    /* a 2x recipe alone does not make a tile */
    M.rc_avail[RC_COFFEE] = false; M.rc_avail[RC_COFFEE_2X] = true;
    caps_default_tiles();
    CHECK(M.n_tiles == 2 && M.tiles[1] == DR_HOT_WATER && !drink_avail(DR_COFFEE));
    /* every drink: the first four */
    caps_set_all(6);
    CHECK(M.n_tiles == 4 && M.tiles[2] == DR_AMERICANO && M.tiles[3] == DR_CAPPUCCINO);
    /* a wanted order: available ones, in order, no repeats */
    caps_apply_tiles((const int8_t[4]){DR_HOT_WATER, DR_LATTE, DR_HOT_WATER, 9});
    CHECK(M.n_tiles == 2 && M.tiles[0] == DR_HOT_WATER && M.tiles[1] == DR_LATTE && M.tiles[2] == -1);
    caps_set_all(2);
    caps_apply_tiles((const int8_t[4]){DR_LATTE, -1, -1, -1}); /* none available: the defaults */
    CHECK(M.n_tiles == 2 && M.tiles[0] == DR_ESPRESSO && M.tiles[1] == DR_COFFEE && !M.rc_avail[RC_ESPRESSO_2X]);
    caps_set_all(3);
    CHECK(M.n_tiles == 3 && M.tiles[2] == DR_HOT_WATER && !M.rc_avail[RC_CAPPUCCINO]);
    caps_set_all(4);
}

static void test_guard(void)
{
    status_view_t v; const char *r = NULL;
    status_view("Idle", true, &v);  CHECK(drink_guard(&v, false, &r) == G_OK);
    status_view("Off", true, &v);   CHECK(drink_guard(&v, false, &r) == G_OK_POWER_ON && !strcmp(r, "The machine will turn on and heat up first."));
    status_view("Idle", true, &v);  CHECK(drink_guard(&v, true, &r) == G_BUSY && !strcmp(r, "The machine is already making a drink."));
    status_view("Cleaning", true, &v); CHECK(drink_guard(&v, false, &r) == G_RINSING && !strcmp(r, "The machine is rinsing. Try again when it's ready."));
    status_view("Preparing", true, &v); CHECK(drink_guard(&v, false, &r) == G_HEATING && !strcmp(r, "The machine is heating up. Try again when it's ready."));
    status_view("Idle", false, &v); CHECK(drink_guard(&v, false, &r) == G_OFFLINE && !strcmp(r, "The machine is offline."));
    status_view("Coffee selected", true, &v); CHECK(drink_guard(&v, false, &r) == G_SELECTED && !strcmp(r, "A drink is selected on the machine. Finish or cancel it there first."));
    status_view("Americano selected", true, &v); CHECK(drink_guard(&v, false, &r) == G_SELECTED);
    status_view("Brewing Coffee", true, &v); CHECK(drink_guard(&v, true, &r) == G_BREWING);
    status_view("Water empty", true, &v); CHECK(drink_guard(&v, false, &r) == G_PROBLEM && !strcmp(r, "Water tank empty"));
    status_view("Making Steam", true, &v); CHECK(drink_guard(&v, false, &r) == G_BREWING);
    status_view("", true, &v);      CHECK(drink_guard(&v, false, &r) == G_OFFLINE);
}

static void test_maint(void)
{
    mtask_out_t o; char b[48];
    double now = (double)local_time(2026, 12, 15, 12);
    maint_compute(MT_GREASE, &(mtask_in_t){true, now - 21*86400, 0}, now, 101, 72, 15, &o);
    CHECK(o.level == ML_OK && o.pct == 35 && !strcmp(o.short_txt, "in 39 days") && !strcmp(o.detail, "21 days ago · 101 cups"));
    maint_compute(MT_GREASE, &(mtask_in_t){true, now - 21*86400, 0}, now, 101, 180, 15, &o);  /* 12/day > 10 -> 30 days */
    CHECK(o.pct == 70 && !strcmp(o.short_txt, "in 9 days"));
    maint_compute(MT_AQUACLEAN, &(mtask_in_t){true, now - 76*86400, 0}, now, 380, 72, 15, &o);
    CHECK(o.level == ML_SOON && o.pct == 84 && !strcmp(o.short_txt, "soon · 14 days") && !strcmp(o.detail, "76 days ago · 380 / 600"));
    maint_compute(MT_AQUACLEAN, &(mtask_in_t){true, now - 10*86400, 0}, now, 1250, 72, 15, &o);
    CHECK(o.level == ML_DUE && o.pct == 100 && !strcmp(o.short_txt, "overdue"));
    maint_compute(MT_AQUACLEAN, &(mtask_in_t){true, now - 10*86400, 0}, now, 500, 72, 15, &o);   /* cups bind: 83 % */
    CHECK(o.level == ML_SOON && !strcmp(o.short_txt, "soon · 100 cups"));
    maint_compute(MT_GREASE, &(mtask_in_t){true, now - 59*86400, 0}, now, 5, 72, 15, &o);
    CHECK(o.level == ML_SOON && !strcmp(o.short_txt, "soon · 1 day"));
    maint_compute(MT_GREASE, &(mtask_in_t){true, now - 5*86400, 0}, now, 5, 72, 15, &o);
    CHECK(o.pct == 8);
    maint_compute(MT_GREASE, &(mtask_in_t){true, now - 100, 0}, now, 0, 72, 15, &o);
    CHECK(o.pct == 4);
    maint_compute(MT_DESCALE, &(mtask_in_t){true, now - 61*86400, 0}, now, 0, 72, 15, &o);
    CHECK(o.level == ML_LIGHT && !o.has_r && !strcmp(o.short_txt, "when light is on") && !strcmp(o.detail, "2 months ago"));
    maint_compute(MT_GREASE, &(mtask_in_t){false, 0, 0}, now, 0, 72, 15, &o);
    CHECK(o.level == ML_UNSET && !strcmp(o.short_txt, "not logged") && !strcmp(o.detail, "tap once done"));
    /* time unknown */
    maint_compute(MT_GREASE, &(mtask_in_t){true, 1796421600, 0}, 1000, 5, 0, 1, &o);
    CHECK(!strcmp(o.short_txt, "—") && !o.has_r);
    fmt_ago(b, sizeof b, -5);        CHECK(!strcmp(b, "—"));
    fmt_ago(b, sizeof b, 20);        CHECK(!strcmp(b, "just now"));
    fmt_ago(b, sizeof b, 12*60);     CHECK(!strcmp(b, "12 min ago"));
    fmt_ago(b, sizeof b, 3*3600);    CHECK(!strcmp(b, "3 h ago"));
    fmt_ago(b, sizeof b, 30*3600);   CHECK(!strcmp(b, "yesterday"));
    fmt_ago(b, sizeof b, 21*86400);  CHECK(!strcmp(b, "21 days ago"));
    /* large numbers */
    maint_compute(MT_AQUACLEAN, &(mtask_in_t){true, now - 400*86400, 0}, now, 99999, 72, 15, &o);
    CHECK(strlen(o.detail) < sizeof o.detail && strlen(o.short_txt) < sizeof o.short_txt);
    /* next service */
    mtask_out_t all[MT_COUNT];
    maint_compute(MT_GREASE, &(mtask_in_t){true, now - 21*86400, 0}, now, 101, 72, 15, &all[MT_GREASE]);
    maint_compute(MT_AQUACLEAN, &(mtask_in_t){true, now - 76*86400, 0}, now, 380, 72, 15, &all[MT_AQUACLEAN]);
    maint_compute(MT_DESCALE, &(mtask_in_t){true, now - 60*86400, 0}, now, 0, 72, 15, &all[MT_DESCALE]);
    CHECK(maint_next(all) == MT_AQUACLEAN);
    maint_compute(MT_GREASE, &(mtask_in_t){false, 0, 0}, now, 0, 72, 15, &all[MT_GREASE]);
    maint_compute(MT_AQUACLEAN, &(mtask_in_t){false, 0, 0}, now, 0, 72, 15, &all[MT_AQUACLEAN]);
    CHECK(maint_next(all) == -1);
}

static char *slurp(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); long n = ftell(f); rewind(f);
    char *s = malloc((size_t)n + 1);
    CHECK(fread(s, 1, (size_t)n, f) == (size_t)n);
    s[n] = 0; fclose(f);
    return s;
}

static void test_chart(void)
{
    static const char *const ids[DR_COUNT] = {"sensor.coffee_panel_espresso_total", "sensor.coffee_panel_coffee_total",
                                              "sensor.coffee_panel_americano_total", "sensor.coffee_panel_cappuccino_total",
                                              "sensor.coffee_panel_latte_macchiato_total", "sensor.coffee_panel_hot_water_total"};
    char *txt = slurp("test/host/stats_dst.json");
    CHECK(txt != NULL);
    if (!txt) return;
    cJSON *stats = cJSON_Parse(txt);
    CHECK(stats != NULL);
    chart_t c;
    int live[DR_COUNT] = {2, 1, 0, 0, 0, 0};
    time_t now = local_time(2026, 10, 28, 9);
    chart_build(&c, PER_7D, stats, ids, now, live);
    CHECK(c.n == 7 && c.valid && c.label[0] == 22 && c.label[3] == 25 && c.v[3][DR_ESPRESSO] == 0 && c.label[6] == 28 && c.v[6][DR_ESPRESSO] == live[DR_ESPRESSO]);
    CHECK(c.v[0][DR_ESPRESSO] == 4 && c.v[0][DR_COFFEE] == 2 && c.v[0][DR_CAPPUCCINO] == 1);      /* 10-22 */
    CHECK(c.v[2][DR_HOT_WATER] == 1 && c.v[1][DR_AMERICANO] == 1 && c.v[3][DR_LATTE] == 0);          /* 10-24 */
    CHECK(c.v[4][DR_LATTE] == 2);
    CHECK(c.label[4] == 26 && c.v[4][DR_ESPRESSO] == 1 && c.v[4][DR_COFFEE] == 2);                  /* after DST end */
    CHECK(c.label[5] == 27 && c.v[5][DR_ESPRESSO] == 6);
    CHECK(chart_axis_max(&c) == 10);  /* fixture max total 9 */
    /* 30 days: the row of 10-21 is in; crosses month boundary */
    chart_build(&c, PER_30D, stats, ids, now, live);
    CHECK(c.n == 30 && c.label[29] == 28 && c.label[0] == 29 && c.label[7] == 6 && c.v[22][DR_ESPRESSO] == 3 && c.label[22] == 21);
    /* 12 months: everything lands in October, last bar is the live month */
    int mlive[DR_COUNT] = {41, 16, 0, 15, 0, 0};
    chart_build(&c, PER_12M, stats, ids, now, mlive);
    CHECK(c.n == 12 && c.label[11] == 10 && c.label[0] == 11 && c.v[11][DR_ESPRESSO] == 41 && c.v[10][DR_ESPRESSO] == 0);
    /* no stats: zeros plus live bar, not valid */
    chart_build(&c, PER_7D, NULL, ids, now, live);
    CHECK(!c.valid && c.v[6][DR_COFFEE] == 1 && c.v[0][DR_ESPRESSO] == 0);
    /* axis steps */
    chart_t a = {.n = 1};
    int exp_in[] = {0, 5, 6, 11, 16, 21, 31, 41, 51, 76, 100, 101, 215};
    int exp_out[] = {5, 5, 10, 15, 20, 30, 40, 50, 75, 100, 100, 110, 220};
    for (size_t i = 0; i < sizeof exp_in / sizeof exp_in[0]; i++) { a.v[0][0] = exp_in[i]; CHECK(chart_axis_max(&a) == exp_out[i]); }
    cJSON_Delete(stats); free(txt);
}

static void test_model_and_mock(void)
{
    coffee_cmd_t cmd = {CMD_STOP, 0};
    model_init();
    model_set_sender(NULL);
    CHECK(!coffee_send(&cmd));                  /* no sender: nothing is sent */
    CHECK(model_take_dirty() && !model_take_dirty());
    CHECK(recipe_drink(RC_ESPRESSO_2X) == DR_ESPRESSO && recipe_drink(RC_HOT_WATER) == DR_HOT_WATER && recipe_drink(RC_COFFEE_2X) == DR_COFFEE);
    CHECK(!strcmp(RECIPE_KEY[RC_COFFEE], "coffee") && RECIPE_CUPS[RC_COFFEE_2X] == 2 && RECIPE_USUAL_S[RC_HOT_WATER] == 30);

    mock_start();
    CHECK(coffee_send(&cmd));
    CHECK(model_take_dirty());
    status_view_t v;
    status_view(M.status, M.link_up, &v);
    CHECK(v.st == MS_IDLE && M.today[DR_COFFEE] == 2 && M.month[DR_ESPRESSO] == 41);
    CHECK(M.chart[PER_7D].v[0][DR_ESPRESSO] == 5 && M.chart[PER_7D].n == 7 && M.chart[PER_7D].v[6][DR_COFFEE] == 2);
    mtask_out_t o;
    double now = (double)time(NULL);
    maint_compute(MT_GREASE, &M.maint[MT_GREASE], now, M.cups_total, M.month[0] + M.month[1] + M.month[2] + M.month[3] + M.month[4] + M.month[5], 15, &o);
    CHECK(!strcmp(o.detail, "21 days ago · 101 cups"));
    maint_compute(MT_AQUACLEAN, &M.maint[MT_AQUACLEAN], now, M.cups_total, 72, 15, &o);
    CHECK(!strcmp(o.detail, "76 days ago · 380 / 600"));

    CHECK(!mock_console("demo", "nope") && !mock_console("other", "ready"));
    CHECK(mock_console("demo", "brewing"));
    status_view(M.status, M.link_up, &v);
    CHECK(v.st == MS_BREWING && v.recipe == RC_ESPRESSO_2X && M.script_busy && now - M.status_changed >= 23);
    CHECK(mock_console("demo", "selected")); status_view(M.status, M.link_up, &v); CHECK(v.st == MS_SELECTED);
    CHECK(mock_console("demo", "rinsing"));  status_view(M.status, M.link_up, &v); CHECK(v.st == MS_RINSING);
    CHECK(mock_console("demo", "water"));    status_view(M.status, M.link_up, &v); CHECK(v.st == MS_PROBLEM);
    CHECK(mock_console("demo", "offline"));  status_view(M.status, M.link_up, &v); CHECK(v.st == MS_OFFLINE);
    CHECK(mock_console("demo", "ready"));    status_view(M.status, M.link_up, &v); CHECK(v.st == MS_IDLE);

    /* cycle: Idle -> selected -> brewing 25 s -> Idle with espresso +2 */
    stub_set_now_ms(1000);
    CHECK(mock_console("demo", "cycle"));
    int before = M.today[DR_ESPRESSO];
    mock_tick();  status_view(M.status, M.link_up, &v); CHECK(v.st == MS_IDLE);
    stub_set_now_ms(1000 + 5000); mock_tick(); status_view(M.status, M.link_up, &v); CHECK(v.st == MS_IDLE);
    stub_set_now_ms(1000 + 6100); mock_tick(); status_view(M.status, M.link_up, &v); CHECK(v.st == MS_SELECTED && v.recipe == RC_ESPRESSO_2X);
    stub_set_now_ms(1000 + 10200); mock_tick(); status_view(M.status, M.link_up, &v); CHECK(v.st == MS_BREWING && M.script_busy);
    stub_set_now_ms(1000 + 10200 + 24000); mock_tick(); status_view(M.status, M.link_up, &v); CHECK(v.st == MS_BREWING);
    stub_set_now_ms(1000 + 10200 + 25100); mock_tick(); status_view(M.status, M.link_up, &v); CHECK(v.st == MS_IDLE && !M.script_busy);
    CHECK(M.today[DR_ESPRESSO] == before + 2 && M.chart[PER_7D].v[6][DR_ESPRESSO] == before + 2);
    stub_set_now_ms(1000 + 10200 + 25100 + 6100); mock_tick(); status_view(M.status, M.link_up, &v); CHECK(v.st == MS_SELECTED);   /* repeats */
    mock_console("demo", "ready");
    stub_set_now_ms(999999); mock_tick(); status_view(M.status, M.link_up, &v); CHECK(v.st == MS_IDLE);   /* tick is inert outside cycle */
}

/* demo mode: drinks, power, Stop and maintenance act on the model; nothing else is involved */
static void test_demo(void)
{
    status_view_t v;
    stub_set_now_ms(500000);
    mock_console("demo", "ready");
    model_set_demo(false);
    demo_start();
    CHECK(model_demo());
    status_view(M.status, M.link_up, &v); CHECK(v.st == MS_IDLE);
    int esp = M.today[DR_ESPRESSO], month = M.month[DR_ESPRESSO];
    double cups = M.cups_total;
    CHECK(coffee_send(&(coffee_cmd_t){CMD_DRINK, RC_ESPRESSO_2X}));
    status_view(M.status, M.link_up, &v); CHECK(v.st == MS_BREWING && v.recipe == RC_ESPRESSO_2X && M.script_busy);
    CHECK(!coffee_send(&(coffee_cmd_t){CMD_DRINK, RC_COFFEE}));                      /* one drink at a time */
    stub_set_now_ms(500000 + 69000); demo_tick_host(); status_view(M.status, M.link_up, &v); CHECK(v.st == MS_BREWING);
    stub_set_now_ms(500000 + 70000); demo_tick_host(); status_view(M.status, M.link_up, &v); CHECK(v.st == MS_IDLE);
    CHECK(M.today[DR_ESPRESSO] == esp + 2 && M.month[DR_ESPRESSO] == month + 2 && M.cups_total == cups + 2);
    CHECK(M.chart[PER_7D].v[M.chart[PER_7D].n - 1][DR_ESPRESSO] == esp + 2);
    /* Stop: back to Ready, not counted */
    CHECK(coffee_send(&(coffee_cmd_t){CMD_DRINK, RC_COFFEE}));
    CHECK(coffee_send(&(coffee_cmd_t){CMD_STOP, 0}));
    status_view(M.status, M.link_up, &v); CHECK(v.st == MS_IDLE && M.today[DR_COFFEE] == 2);
    CHECK(!coffee_send(&(coffee_cmd_t){CMD_STOP, 0}));                                /* nothing to stop */
    /* power: off after rinsing, on after heating, a drink from Off heats first */
    stub_set_now_ms(600000); CHECK(coffee_send(&(coffee_cmd_t){CMD_POWER, 0}));
    status_view(M.status, M.link_up, &v); CHECK(v.st == MS_RINSING);
    stub_set_now_ms(605000); demo_tick_host(); status_view(M.status, M.link_up, &v); CHECK(v.st == MS_OFF);
    /* a confirmed target the machine is already in: nothing happens */
    CHECK(!coffee_send(&(coffee_cmd_t){CMD_POWER, 0}));
    status_view(M.status, M.link_up, &v); CHECK(v.st == MS_OFF);
    CHECK(power_target_ok(MS_OFF, 1) && !power_target_ok(MS_OFF, 0) && power_target_ok(MS_IDLE, 0) &&
          !power_target_ok(MS_IDLE, 1) && power_target_ok(MS_HEATING, 0) && !power_target_ok(MS_OFFLINE, 1) &&
          !power_target_ok(MS_OFFLINE, 0));
    CHECK(coffee_send(&(coffee_cmd_t){CMD_DRINK, RC_HOT_WATER}));
    status_view(M.status, M.link_up, &v); CHECK(v.st == MS_HEATING);
    stub_set_now_ms(610000); demo_tick_host(); status_view(M.status, M.link_up, &v); CHECK(v.st == MS_BREWING && v.recipe == RC_HOT_WATER);
    /* maintenance done: logged now, at the current cup count */
    CHECK(coffee_send(&(coffee_cmd_t){CMD_MAINT_DONE, MT_AQUACLEAN}));
    CHECK(M.maint[MT_AQUACLEAN].logged && M.maint[MT_AQUACLEAN].cups_at == M.cups_total);
    CHECK(backend_current() == &BACKEND_DEMO && !strcmp(backend_current()->name, "demo") && backend_current()->has_history());
    /* demo caps: the machine's drink set; a drink it does not have is refused */
    stub_set_now_ms(700000); demo_tick_host();
    stub_set_now_ms(800000); demo_tick_host(); /* the hot water is done */
    CHECK(!demo_caps(5) && !demo_caps(1));
    CHECK(demo_caps(2) && M.n_tiles == 2 && !M.rc_avail[RC_HOT_WATER] && !M.rc_avail[RC_COFFEE_2X]);
    CHECK(!coffee_send(&(coffee_cmd_t){CMD_DRINK, RC_HOT_WATER}) && !coffee_send(&(coffee_cmd_t){CMD_DRINK, RC_ESPRESSO_2X}));
    CHECK(demo_caps(3) && M.n_tiles == 3 && M.tiles[2] == DR_HOT_WATER);
    mock_console("demo", "ready"); /* scenes keep the drink set */
    CHECK(M.n_tiles == 3 && M.rc_avail[RC_HOT_WATER] && !M.rc_avail[RC_CAPPUCCINO]);
    CHECK(demo_caps(4) && M.n_tiles == 4 && M.tiles[2] == DR_CAPPUCCINO && M.rc_avail[RC_COFFEE_2X]);
    model_set_demo(false);
}

/* A CONTROLS=0 build (or the controls off): the UI refuses machine commands, but demo mode works in every build */
static void test_demo_controls_locked(void)
{
    settings_test_lock(true);
    settings_set_controls(true);
    model_set_demo(false);
    CHECK(!S.controls && settings_commands_off()); /* outside demo: refused */
    stub_set_now_ms(900000);
    demo_start();
    status_view_t v;
    status_view(M.status, M.link_up, &v);
    CHECK(model_demo() && !settings_commands_off() && v.st == MS_IDLE);
    CHECK(coffee_send(&(coffee_cmd_t){CMD_DRINK, RC_ESPRESSO}));
    stub_set_now_ms(1000000); demo_tick_host(); /* the drink is done */
    status_view(M.status, M.link_up, &v); CHECK(v.st == MS_IDLE);
    CHECK(coffee_send(&(coffee_cmd_t){CMD_POWER, 0}));
    status_view(M.status, M.link_up, &v); CHECK(v.st == MS_RINSING);
    model_set_demo(false);
    CHECK(settings_commands_off()); /* demo left: refused again */
    settings_test_lock(false);
    settings_set_controls(true);
    CHECK(!settings_commands_off());
}

int main(void)
{
    setenv("TZ", "EET-2EEST,M3.5.0/3,M10.5.0/4", 1);
    tzset();
    test_status();
    test_status_americano();
    test_status_latte();
    test_recipe_keys();
    test_roles_default();
    test_caps_default_tiles();
    test_guard();
    test_maint();
    test_chart();
    test_model_and_mock();
    test_demo();
    test_demo_controls_locked();
    if (fails) { printf("%d of %d checks failed\n", fails, checks); return 1; }
    printf("all tests passed (%d checks)\n", checks);
    return 0;
}
