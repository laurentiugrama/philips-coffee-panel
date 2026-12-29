/* Coffee contract, read side: subscribe_entities messages and statistics results into the model (design 5.1).
   Every hook runs in the link's task with the model lock held. Unknown entities are ignored; a malformed value
   leaves the previous one. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hub.h"
#include "roles.h"
#include "store.h"

#define CLOCK_OK 1577836800 /* 2020-01-01: before this the clock has not been set by SNTP */

typedef enum { E_TODAY, E_MONTH, E_TOTAL, E_CUPS, E_DT, E_CUPS_AT, E_LAST } ekind_t;
typedef struct { const char *id; ekind_t kind; int idx; } entity_t;

/* The Home Assistant package (homeassistant/coffee_panel.yaml): fixed English ids. The machine's status sensor is
   not here: its id comes from the machine mapping (roles.h). */
#define PKG "coffee_panel_"
#define DRINK_ENT(key, d)                                                                       \
    {"sensor." PKG key "_today", E_TODAY, d}, {"sensor." PKG key "_month", E_MONTH, d},       \
    {"counter." PKG key "_total", E_TOTAL, d}
static const entity_t ENTITIES[] = {
    DRINK_ENT("espresso", DR_ESPRESSO), DRINK_ENT("coffee", DR_COFFEE), DRINK_ENT("americano", DR_AMERICANO),
    DRINK_ENT("cappuccino", DR_CAPPUCCINO), DRINK_ENT("latte_macchiato", DR_LATTE), DRINK_ENT("hot_water", DR_HOT_WATER),
    {"sensor." PKG "cups_total", E_CUPS, 0},
    {"input_datetime." PKG "grease_last", E_DT, MT_GREASE},
    {"input_datetime." PKG "aquaclean_last", E_DT, MT_AQUACLEAN},
    {"input_datetime." PKG "descale_last", E_DT, MT_DESCALE},
    {"input_datetime." PKG "last_counted_at", E_LAST, 0}, /* the blueprint's time of the last counted drink */
    {"input_number." PKG "grease_cups", E_CUPS_AT, MT_GREASE},
    {"input_number." PKG "aquaclean_cups", E_CUPS_AT, MT_AQUACLEAN},
};
#define N_ENT (sizeof ENTITIES / sizeof ENTITIES[0])

/* Long-term statistics behind the history chart: the package's total sensors, which mirror the counters with
   state_class total_increasing (a counter itself has no statistics). */
const char *const STAT_IDS[DR_COUNT] = {"sensor." PKG "espresso_total", "sensor." PKG "coffee_total",
                                        "sensor." PKG "americano_total", "sensor." PKG "cappuccino_total",
                                        "sensor." PKG "latte_macchiato_total", "sensor." PKG "hot_water_total"};

static bool s_pkg; /* an entity of the package was seen: counts and history come from HA */
bool coffee_has_package(void) { return s_pkg; }
/* no package in HA's first snapshot: the panel counts drinks itself (store.c), until it restarts */
static bool s_local;
bool coffee_local_store(void) { return s_local && !s_pkg; }
static bool s_first; /* the next "a" is the snapshot of a new subscription */

/* input_datetime attributes arrive separately in a change, so each is kept until both are known */
static double s_dt_year[MT_COUNT], s_dt_ts[MT_COUNT];

cJSON *coffee_entity_list(void)
{
    cJSON *a = cJSON_CreateArray();
    char st[96];
    for (int r = 0; r < ER_COUNT; r++) { /* every role: the ones HA has come back in the snapshot (ha_discovery.c) */
        if (roles_entity_id((erole_t)r, st, sizeof st)) cJSON_AddItemToArray(a, cJSON_CreateString(st));
        if (roles_entity_id_alt((erole_t)r, st, sizeof st)) cJSON_AddItemToArray(a, cJSON_CreateString(st)); /* Play/Pause */
    }
    for (size_t i = 0; i < N_ENT; i++) cJSON_AddItemToArray(a, cJSON_CreateString(ENTITIES[i].id));
    return a;
}

/* A number from a state string; false for "unavailable", "unknown", "", trailing text, NaN. */
static bool num(const cJSON *s, double *out)
{
    if (!cJSON_IsString(s) || !s->valuestring[0]) return false;
    char *end;
    double v = strtod(s->valuestring, &end);
    if (*end || !isfinite(v)) return false;
    *out = v;
    return true;
}

/* A count from a state string: "unknown" / "unavailable" (a utility meter before the first brew of that drink) is 0;
   false for "", trailing text, NaN. */
static bool count(const cJSON *s, double *out)
{
    if (cJSON_IsString(s) && (!strcmp(s->valuestring, "unknown") || !strcmp(s->valuestring, "unavailable"))) {
        *out = 0;
        return true;
    }
    return num(s, out);
}

/* The last bar of a cached chart is the live count. */
static void refresh_live(void)
{
    for (int p = 0; p < PER_COUNT; p++) {
        chart_t *c = &M.chart[p];
        if (!c->valid || c->n < 1) continue;
        for (int d = 0; d < DR_COUNT; d++) c->v[c->n - 1][d] = clamp16(p == PER_12M ? M.month[d] : M.today[d]);
    }
}

static void dt_update(int t)
{
    M.maint[t].logged = s_dt_year[t] >= 2020 && s_dt_ts[t] >= CLOCK_OK;
    M.maint[t].last_ts = M.maint[t].logged ? s_dt_ts[t] : 0;
}

static void apply(const entity_t *e, const cJSON *state, const cJSON *attrs, double lc)
{
    double v;
    s_pkg = true;
    switch (e->kind) {
    case E_TODAY:
        if (count(state, &v) && v >= 0) M.today[e->idx] = (int)lround(v);
        break;
    case E_MONTH:
        if (count(state, &v) && v >= 0) M.month[e->idx] = (int)lround(v);
        break;
    case E_TOTAL:
        if (count(state, &v) && v >= 0) M.total[e->idx] = (int)lround(v);
        if (lc > 0) M.total_changed[e->idx] = lc;
        break;
    case E_CUPS:
        if (num(state, &v) && v >= 0) M.cups_total = v;
        break;
    case E_CUPS_AT:
        if (num(state, &v) && v >= 0) M.maint[e->idx].cups_at = v;
        break;
    case E_LAST: {
        const cJSON *ts = cJSON_GetObjectItemCaseSensitive(attrs, "timestamp");
        if (cJSON_IsNumber(ts) && ts->valuedouble >= CLOCK_OK) M.last_drink_ts = ts->valuedouble;
        break;
    }
    case E_DT: {
        const cJSON *y = cJSON_GetObjectItemCaseSensitive(attrs, "year");
        const cJSON *ts = cJSON_GetObjectItemCaseSensitive(attrs, "timestamp");
        if (cJSON_IsNumber(y)) s_dt_year[e->idx] = y->valuedouble;
        if (cJSON_IsNumber(ts)) s_dt_ts[e->idx] = ts->valuedouble;
        if (cJSON_IsNumber(y) || cJSON_IsNumber(ts)) dt_update(e->idx);
        break;
    }
    }
}

static void apply_status(const cJSON *state, double lc)
{
    if (!cJSON_IsString(state)) return;
    strlcpy(M.status, state->valuestring, sizeof M.status);
    if (lc > 0) M.status_changed = lc;
}

static bool is_status(const char *id)
{
    char st[96];
    return roles_entity_id(ER_STATUS, st, sizeof st) && !strcmp(id, st);
}

static const entity_t *find(const char *id)
{
    for (size_t i = 0; i < N_ENT; i++)
        if (!strcmp(ENTITIES[i].id, id)) return &ENTITIES[i];
    return NULL;
}

/* 7-day chart for Home/Stats when none is cached: at connect, then at most every 30 s while the clock was unknown */
static void fetch_7d_if_missing(bool on_connect)
{
    static int64_t tried_ms;
    if (!M.link_up || M.chart[PER_7D].valid || coffee_local_store() || time(NULL) < CLOCK_OK) return;
    int64_t now = model_now_ms();
    if (!on_connect && tried_ms && now - tried_ms < 30000) return;
    tried_ms = now;
    hub_coffee_send(&(coffee_cmd_t){CMD_FETCH_CHART, PER_7D});
}

void coffee_on_event(const cJSON *event)
{
    if (!cJSON_IsObject(event) || model_demo()) return;
    const cJSON *add = cJSON_GetObjectItemCaseSensitive(event, "a");
    const cJSON *chg = cJSON_GetObjectItemCaseSensitive(event, "c");
    const cJSON *it;
    /* full state: {"a": {id: {"s": state, "a": attrs, "lc": epoch}}} */
    cJSON_ArrayForEach(it, add) {
        if (!it->string) continue;
        const cJSON *lc = cJSON_GetObjectItemCaseSensitive(it, "lc");
        if (is_status(it->string)) {
            apply_status(cJSON_GetObjectItemCaseSensitive(it, "s"), cJSON_IsNumber(lc) ? lc->valuedouble : -1);
            continue;
        }
        const entity_t *e = find(it->string);
        if (!e) continue;
        apply(e, cJSON_GetObjectItemCaseSensitive(it, "s"), cJSON_GetObjectItemCaseSensitive(it, "a"),
              cJSON_IsNumber(lc) ? lc->valuedouble : -1);
    }
    /* diff: {"c": {id: {"+": {"s": .., "lc": .., "a": {"+": {changed attrs}}}}}} */
    cJSON_ArrayForEach(it, chg) {
        const cJSON *plus = cJSON_GetObjectItemCaseSensitive(it, "+");
        if (!it->string || !cJSON_IsObject(plus)) continue;
        const cJSON *lc = cJSON_GetObjectItemCaseSensitive(plus, "lc");
        if (is_status(it->string)) {
            apply_status(cJSON_GetObjectItemCaseSensitive(plus, "s"), cJSON_IsNumber(lc) ? lc->valuedouble : -1);
            continue;
        }
        const entity_t *e = find(it->string);
        if (!e) continue;
        const cJSON *a = cJSON_GetObjectItemCaseSensitive(plus, "a");
        apply(e, cJSON_GetObjectItemCaseSensitive(plus, "s"), cJSON_GetObjectItemCaseSensitive(a, "+"),
              cJSON_IsNumber(lc) ? lc->valuedouble : -1);
    }
    if (add) {
        ha_disc_snapshot(add, s_first);
        if (s_first && !s_pkg && !s_local) { /* no package: counts, history and maintenance from the local store */
            printf("ha: no coffee_panel package in Home Assistant: the panel counts drinks itself\n");
            s_local = true;
            store_init();
        }
        s_first = false;
        M.snapshot = true;
    }
    if (coffee_local_store()) store_on_status(M.status, model_now_ms(), time(NULL));
    refresh_live();
    model_dirty();
    fetch_7d_if_missing(false);
    hub_coffee_tick();
}

void coffee_on_result(int kind, const cJSON *result)
{
    if (kind == K_REGISTRY) {
        ha_disc_registry(cJSON_IsObject(result) ? result : NULL);
        return;
    }
    if (kind < K_STATS_7D || kind > K_STATS_12M || !cJSON_IsObject(result) || model_demo()) return; /* refused or a plain call */
    period_t p = kind == K_STATS_7D ? PER_7D : kind == K_STATS_30D ? PER_30D : PER_12M;
    chart_build(&M.chart[p], p, result, STAT_IDS, time(NULL), p == PER_12M ? M.month : M.today);
    M.chart_ms[p] = model_now_ms();
    model_dirty();
}

void coffee_on_link(bool up)
{
    if (model_demo()) return;
    M.link_up = up;
    if (up) s_first = true;
    else if (coffee_local_store()) store_on_status("unavailable", model_now_ms(), time(NULL));
    model_dirty();
    hub_coffee_tick();
    if (up) fetch_7d_if_missing(true);
}

void coffee_on_second(void)
{
    static int64_t minute_ms;
    hub_coffee_tick();
    model_lock();
    int64_t now = model_now_ms();
    /* once a minute with the same status: moves "today" past midnight on an idle machine */
    if (coffee_local_store() && !model_demo() && now - minute_ms >= 60000) {
        minute_ms = now;
        store_on_status(M.link_up ? M.status : "unavailable", now, time(NULL));
    }
    model_unlock();
}

#ifndef ESP_PLATFORM
void coffee_parse_test_reset(void) /* host tests: as after a restart */
{
    s_pkg = s_local = s_first = false;
    memset(s_dt_year, 0, sizeof s_dt_year);
    memset(s_dt_ts, 0, sizeof s_dt_ts);
    roles_set_prefix("coffee_machine");
    roles_set_play_pause_alias(false);
}
#endif
