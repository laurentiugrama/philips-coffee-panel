/* Demo backend: sample data and scripted machine states for UI work and tests, and demo mode (the machine simulated
   on the data the panel shows). Never touches the network. */
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "backend.h"
#ifdef ESP_PLATFORM
#include "esp_log.h"
#include "esp_timer.h"
#endif

typedef enum { CY_OFF, CY_IDLE, CY_SELECTED, CY_BREWING } cy_t;
static struct { bool on; cy_t phase; int64_t since_ms; } s_cycle;

static void set_status(const char *st, bool busy)
{
    snprintf(M.status, sizeof M.status, "%s", st);
    M.status_changed = (double)time(NULL);
    M.script_busy = busy;
    M.link_up = true;
}

/* 7 days of the mockup (Dec 9-15) plus a plausible 30-day and 12-month series. */
static void fill_charts(time_t now)
{
    static const int16_t D7[6][DR_COUNT] = {{5,1,0,2,0,0},{7,1,0,1,0,0},{4,1,0,2,0,0},{3,1,0,1,0,0},{6,2,0,1,0,0},{5,0,0,1,0,0}};
    chart_t *c = &M.chart[PER_7D];
    memset(c, 0, sizeof *c);
    c->n = 7; c->valid = true;
    for (int i = 0; i < 6; i++) memcpy(c->v[i], D7[i], sizeof D7[i]);
    for (int d = 0; d < DR_COUNT; d++) c->v[6][d] = clamp16(M.today[d]);

    c = &M.chart[PER_30D];
    memset(c, 0, sizeof *c);
    c->n = 30; c->valid = true;
    for (int i = 0; i < 29; i++) memcpy(c->v[i], D7[i % 6], sizeof D7[0]);
    for (int d = 0; d < DR_COUNT; d++) c->v[29][d] = clamp16(M.today[d]);

    c = &M.chart[PER_12M];
    memset(c, 0, sizeof *c);
    c->n = 12; c->valid = true;
    for (int i = 0; i < 11; i++)
        for (int d = 0; d < DR_COUNT; d++) c->v[i][d] = (int16_t)(D7[i % 6][d] * 5 + i % 3);
    for (int d = 0; d < DR_COUNT; d++) c->v[11][d] = clamp16(M.month[d]);

    for (int p = 0; p < PER_COUNT; p++) {          /* labels: day of month / month number, ending today */
        int n = M.chart[p].n;
        for (int i = 0; i < n; i++) {
            struct tm t;
            localtime_r(&now, &t);
            t.tm_hour = 12; t.tm_isdst = -1;
            if (p == PER_12M) { t.tm_mday = 1; t.tm_mon -= n - 1 - i; }
            else t.tm_mday -= n - 1 - i;
            time_t tt = mktime(&t);
            localtime_r(&tt, &t);
            M.chart[p].label[i] = (int8_t)(p == PER_12M ? t.tm_mon + 1 : t.tm_mday);
        }
        M.chart_ms[p] = model_now_ms();
    }
}

static void fill_counts(time_t now);
static void load_ready(void)
{
    time_t now = time(NULL);
    bool avail[RC_COUNT]; /* the scenes keep the machine's capabilities */
    int8_t tiles[4];
    bool pw = M.can_power, stop = M.can_stop;
    int n_tiles = M.n_tiles;
    memcpy(avail, M.rc_avail, sizeof avail);
    memcpy(tiles, M.tiles, sizeof tiles);
    memset(&M, 0, sizeof M);
    memcpy(M.rc_avail, avail, sizeof avail);
    memcpy(M.tiles, tiles, sizeof tiles);
    M.can_power = pw; M.can_stop = stop; M.n_tiles = n_tiles;
    M.snapshot = true;
    set_status("Idle", false);
    fill_counts(now);
}

/* the sample counts, maintenance and charts */
static void fill_counts(time_t now)
{
    static const int today[DR_COUNT] = {0, 2, 0, 1, 0, 0}, month[DR_COUNT] = {41, 16, 0, 15, 0, 0};
    static const int total[DR_COUNT] = {412, 198, 0, 151, 0, 12};
    memcpy(M.today, today, sizeof today);
    memcpy(M.month, month, sizeof month);
    memcpy(M.total, total, sizeof total);
    for (int d = 0; d < DR_COUNT; d++) M.total_changed[d] = (double)now - 86400.0 * (d + 1);
    M.total_changed[DR_COFFEE] = (double)now - 12 * 60;          /* last drink: coffee, 12 min ago */
    M.cups_total = 1234;
    M.maint[MT_GREASE]   = (mtask_in_t){true, (double)now - 21 * 86400.0, 1234 - 101};
    M.maint[MT_AQUACLEAN] = (mtask_in_t){true, (double)now - 76 * 86400.0, 1234 - 380};
    M.maint[MT_DESCALE]  = (mtask_in_t){true, (double)now - 60 * 86400.0, 0};
    fill_charts(now);
}

static void apply(const char *name)
{
    s_cycle.on = false;
    load_ready();
    if (!strcmp(name, "ready")) return;
    if (!strcmp(name, "brewing")) { set_status("Brewing 2x Espresso", true); M.status_changed -= 24; }
    else if (!strcmp(name, "selected")) set_status("Coffee selected", false);
    else if (!strcmp(name, "rinsing")) set_status("Cleaning", false);
    else if (!strcmp(name, "water")) set_status("Water empty", false);
    else if (!strcmp(name, "offline")) { set_status("unavailable", false); M.link_up = false; }
    else if (!strcmp(name, "cycle")) { s_cycle.on = true; s_cycle.phase = CY_OFF; }
}

static const char *const SCENES[] = {"ready", "brewing", "selected", "rinsing", "water", "offline", "cycle"};

void mock_tick(void)
{
    if (!s_cycle.on) return;
    int64_t now = model_now_ms();
    model_lock();
    cy_t next = s_cycle.phase;
    int64_t dwell = now - s_cycle.since_ms;
    switch (s_cycle.phase) {
    case CY_OFF: next = CY_IDLE; break;                                   /* first tick: start in Idle */
    case CY_IDLE: if (dwell >= 6000) next = CY_SELECTED; break;
    case CY_SELECTED: if (dwell >= 4000) next = CY_BREWING; break;
    case CY_BREWING: if (dwell >= 25000) next = CY_IDLE; break;
    }
    if (next != s_cycle.phase || s_cycle.phase == CY_OFF) {
        if (s_cycle.phase == CY_BREWING && next == CY_IDLE) {             /* drink done: 2 espressos */
            M.today[DR_ESPRESSO] += 2; M.month[DR_ESPRESSO] += 2; M.total[DR_ESPRESSO] += 2;
            M.total_changed[DR_ESPRESSO] = (double)time(NULL);
            M.cups_total += 2;
            M.chart[PER_7D].v[6][DR_ESPRESSO] = M.today[DR_ESPRESSO];
            M.chart[PER_30D].v[29][DR_ESPRESSO] = M.today[DR_ESPRESSO];
            M.chart[PER_12M].v[11][DR_ESPRESSO] = M.month[DR_ESPRESSO];
        }
        s_cycle.phase = next;
        s_cycle.since_ms = now;
        if (next == CY_IDLE) set_status("Idle", false);
        else if (next == CY_SELECTED) set_status("2x Espresso selected", false);
        else set_status("Brewing 2x Espresso", true);
        model_dirty();
    }
    model_unlock();
}

static bool mock_send(const coffee_cmd_t *c)
{
    static const char *const T[] = {"drink", "power", "maint_done", "stop", "fetch_chart"};
#ifdef ESP_PLATFORM
    ESP_LOGI("mock", "cmd %s arg %d (not sent)", T[c->type], c->arg);
#else
    fprintf(stderr, "mock cmd %s arg %d (not sent)\n", T[c->type], c->arg);
#endif
    return true;
}

bool mock_console(const char *cmd, const char *a)
{
    if (!cmd || strcmp(cmd, "demo")) return false;
    if (a && !strcmp(a, "mode")) { demo_start(); return true; } /* the clock's long press, from the console */
    for (size_t i = 0; a && i < sizeof SCENES / sizeof SCENES[0]; i++) {
        if (strcmp(a, SCENES[i])) continue;
        model_lock();
        apply(a);
        if (s_cycle.on) s_cycle.since_ms = model_now_ms();
        model_unlock();
        model_dirty();
        return true;
    }
    return false;
}

/* ---- demo mode: the machine simulated on the data the panel shows ---- */

/* The machine's own status words (what the ESPHome component reports), so the panel maps them exactly as it maps
   the real ones. */
static const char *const DEMO_HA_DRINK[RC_COUNT] = {"Brewing Espresso", "Brewing 2x Espresso", "Brewing Coffee",
                                                   "Brewing 2x Coffee", "Brewing Americano", "Brewing Cappuccino",
                                                   "Brewing Latte Macchiato", "Making Hot Water"};
#define DEMO_HEAT_MS 5000  /* Off -> Preparing -> Idle */
#define DEMO_RINSE_MS 5000 /* Idle -> Cleaning -> Off */
typedef enum { DM_NONE, DM_HEAT, DM_HEAT_THEN_BREW, DM_BREW, DM_RINSE } dm_t;
static struct { dm_t phase; recipe_t r; int64_t since_ms, dur_ms; } s_demo;

static void demo_phase(dm_t ph, int64_t dur_ms)
{
    s_demo.phase = ph;
    s_demo.since_ms = model_now_ms();
    s_demo.dur_ms = dur_ms;
}

static void demo_brew(recipe_t r)
{
    s_demo.r = r;
    set_status(DEMO_HA_DRINK[r], true);
    demo_phase(DM_BREW, RECIPE_USUAL_S[r] * 1000LL);
}

/* a drink finished: the counters, the last-drink time and today's bars move as HA would report them */
static void demo_count(recipe_t r)
{
    drink_t d = recipe_drink(r);
    int cups = RECIPE_CUPS[r];
    M.today[d] += cups; M.month[d] += cups; M.total[d] += cups;
    M.total_changed[d] = (double)time(NULL);
    M.cups_total += cups;
    for (int p = 0; p < PER_COUNT; p++) {
        chart_t *c = &M.chart[p];
        if (c->valid && c->n > 0) c->v[c->n - 1][d] = clamp16(p == PER_12M ? M.month[d] : M.today[d]);
    }
}

static void demo_tick(void)
{
    if (!model_demo() || s_demo.phase == DM_NONE) return;
    model_lock();
    if (model_now_ms() - s_demo.since_ms >= s_demo.dur_ms) {
        switch (s_demo.phase) {
        case DM_HEAT: set_status("Idle", false); s_demo.phase = DM_NONE; break;
        case DM_HEAT_THEN_BREW: demo_brew(s_demo.r); break;
        case DM_BREW: demo_count(s_demo.r); set_status("Idle", false); s_demo.phase = DM_NONE; break;
        case DM_RINSE: set_status("Off", false); s_demo.phase = DM_NONE; break;
        default: break;
        }
        model_dirty();
    }
    model_unlock();
}

static bool demo_send(const coffee_cmd_t *c)
{
    model_lock();
    bool ok = true;
    status_view_t sv;
    status_view(M.status, M.link_up, &sv);
    switch (c->type) {
    case CMD_DRINK:
        if (c->arg < 0 || c->arg >= RC_COUNT || !M.rc_avail[c->arg] || s_demo.phase != DM_NONE) { ok = false; break; }
        if (sv.st == MS_OFF) {
            s_demo.r = (recipe_t)c->arg;
            set_status("Preparing", true);
            demo_phase(DM_HEAT_THEN_BREW, DEMO_HEAT_MS);
        } else {
            demo_brew((recipe_t)c->arg);
        }
        break;
    case CMD_POWER:
        if (!M.can_power || !power_target_ok(sv.st, c->arg)) { ok = false; break; }
        if (sv.st == MS_OFF) { set_status("Preparing", false); demo_phase(DM_HEAT, DEMO_HEAT_MS); }
        else { set_status("Cleaning", false); demo_phase(DM_RINSE, DEMO_RINSE_MS); }
        break;
    case CMD_STOP:
        if (!M.can_stop || s_demo.phase != DM_BREW) { ok = false; break; }
        set_status("Idle", false); /* stopped: the drink is not counted */
        s_demo.phase = DM_NONE;
        break;
    case CMD_MAINT_DONE:
        if (c->arg < 0 || c->arg >= MT_COUNT) { ok = false; break; }
        M.maint[c->arg] = (mtask_in_t){true, (double)time(NULL), M.cups_total};
        break;
    case CMD_FETCH_CHART: break; /* the charts are already in the model */
    }
    model_unlock();
    if (ok) model_dirty();
    return ok;
}

#ifdef ESP_PLATFORM
static void tick_cb(void *arg) { (void)arg; mock_tick(); demo_tick(); }
#endif

static void start_timer(void)
{
#ifdef ESP_PLATFORM
    static esp_timer_handle_t tmr;
    if (!tmr) {
        const esp_timer_create_args_t args = {.callback = tick_cb, .name = "mock"};
        if (esp_timer_create(&args, &tmr) == ESP_OK) esp_timer_start_periodic(tmr, 250 * 1000);
    }
#endif
}

static bool s_mock; /* started without a network config: demo data, commands only logged */
static bool demo_history(void);
static const backend_t BACKEND_MOCK = {.name = "demo", .start = mock_start, .send = mock_send, .has_history = demo_history};

void mock_start(void)
{
    s_mock = true;
    backend_select(&BACKEND_MOCK);
    model_lock();
    apply("ready");
    model_unlock();
    model_dirty();
    start_timer();
}

static bool demo_history(void) { return true; } /* the demo's counts and charts are in the model */

const backend_t BACKEND_DEMO = {.name = "demo", .start = demo_start, .send = demo_send, .has_history = demo_history};

/* whether the model holds any count or chart bar worth simulating on */
static bool has_data(void)
{
    for (int d = 0; d < DR_COUNT; d++)
        if (M.today[d] || M.month[d] || M.total[d]) return true;
    for (int p = 0; p < PER_COUNT; p++)
        for (int i = 0; M.chart[p].valid && i < M.chart[p].n; i++)
            for (int d = 0; d < DR_COUNT; d++)
                if (M.chart[p].v[i][d]) return true;
    return false;
}

/* Starts from what the panel shows now; the backend's updates are ignored from here on (coffee_parse.c). */
void demo_start(void)
{
    model_lock();
    model_set_demo(true);
    backend_select(&BACKEND_DEMO);
    status_view_t sv;
    status_view(M.status, M.link_up, &sv);
    M.link_up = true;
    M.snapshot = true;
    M.script_busy = false;
    if (sv.st != MS_OFF) set_status("Idle", false); /* a real brew or problem in progress is not simulated */
    M.last_drink_ts = 0; /* the demo's drinks: their counters' times */
    if (!has_data()) fill_counts(time(NULL)); /* nothing to show yet (HA's counts are all 0): the sample data */
    else if (!M.chart[PER_7D].valid) fill_charts(time(NULL));
    s_demo.phase = DM_NONE;
    model_unlock();
    model_dirty();
    start_timer();
}

bool demo_caps(int n_drinks)
{
    if (n_drinks < 2 || n_drinks > 4 || (!s_mock && !model_demo())) return false; /* never the live machine's caps */
    model_lock();
    caps_set_all(n_drinks);
    model_unlock();
    model_dirty();
    return true;
}

#ifndef ESP_PLATFORM
void demo_tick_host(void) { demo_tick(); }
#endif
