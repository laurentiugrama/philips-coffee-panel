/* Coffee contract, write side: panel commands into Home Assistant messages (design 5.2).
   Nothing is queued: a command is sent once, or refused while the link is down. */
#include <stdio.h>
#include <string.h>
#include "backend.h"
#include "hub.h"
#include "roles.h"
#include "settings.h"
#include "store.h"

#define CLOCK_OK 1577836800
#define HEAT_TIMEOUT_MS 120000  /* Off: power on, wait for Idle */
#define SELECT_TIMEOUT_MS 15000 /* select_*: wait for "<drink> selected" */
#define BREW_TIMEOUT_MS 30000   /* start pressed: wait for Brewing / Making */
extern const char *const STAT_IDS[DR_COUNT]; /* coffee_parse.c */

static cJSON *service(const char *domain, const char *svc)
{
    cJSON *m = cJSON_CreateObject();
    cJSON_AddStringToObject(m, "type", "call_service");
    cJSON_AddStringToObject(m, "domain", domain);
    cJSON_AddStringToObject(m, "service", svc);
    return m;
}

static void iso_utc(char *buf, size_t n, time_t t)
{
    struct tm u;
    gmtime_r(&t, &u);
    strftime(buf, n, "%Y-%m-%dT%H:%M:%S+00:00", &u);
}

/* Local midnight `days` calendar days from today (negative = past); never steps in 86400 s. */
static time_t midnight(time_t now, int days)
{
    struct tm t;
    localtime_r(&now, &t);
    t.tm_hour = t.tm_min = t.tm_sec = 0;
    t.tm_mday += days;
    t.tm_isdst = -1;
    return mktime(&t);
}
static time_t month_start(time_t now, int months_back)
{
    struct tm t;
    localtime_r(&now, &t);
    t.tm_hour = t.tm_min = t.tm_sec = 0;
    t.tm_mday = 1;
    t.tm_mon -= months_back;
    t.tm_isdst = -1;
    return mktime(&t);
}

static cJSON *chart_msg(period_t p, time_t now)
{
    cJSON *m = cJSON_CreateObject();
    char s[32], e[32];
    cJSON_AddStringToObject(m, "type", "recorder/statistics_during_period");
    if (p == PER_12M) {
        iso_utc(s, sizeof s, month_start(now, 11));
        iso_utc(e, sizeof e, month_start(now, 0));
    } else {
        iso_utc(s, sizeof s, midnight(now, p == PER_7D ? -6 : -29));
        iso_utc(e, sizeof e, midnight(now, 0));
    }
    cJSON_AddStringToObject(m, "start_time", s);
    cJSON_AddStringToObject(m, "end_time", e);
    cJSON *ids = cJSON_AddArrayToObject(m, "statistic_ids");
    for (int d = 0; d < DR_COUNT; d++) cJSON_AddItemToArray(ids, cJSON_CreateString(STAT_IDS[d]));
    cJSON_AddStringToObject(m, "period", p == PER_12M ? "month" : "day");
    cJSON *types = cJSON_AddArrayToObject(m, "types");
    cJSON_AddItemToArray(types, cJSON_CreateString("change"));
    cJSON_AddObjectToObject(m, "units");
    return m;
}


static cJSON *press(erole_t r)
{
    char id[96];
    if (!roles_entity_id(r, id, sizeof id)) return NULL;
    cJSON *m = service("button", "press");
    cJSON_AddStringToObject(cJSON_AddObjectToObject(m, "target"), "entity_id", id);
    return m;
}

static cJSON *switch_set(erole_t r, bool on)
{
    char id[96];
    if (!roles_entity_id(r, id, sizeof id)) return NULL;
    cJSON *m = service("switch", on ? "turn_on" : "turn_off");
    cJSON_AddStringToObject(cJSON_AddObjectToObject(m, "target"), "entity_id", id);
    return m;
}

/* maintenance done: the cup count it was done at (grease, AquaClean), then the package's "last done" date. The date
   goes last, so a failed second call leaves the count written and the date unchanged. */
static bool maint_done(mtask_t t)
{
    char id[64];
    time_t now = time(NULL);
    if (now < CLOCK_OK) return false; /* clock unknown: no 1970 date */
    if (t != MT_DESCALE) {            /* descaling follows the machine's light, not a cup count */
        snprintf(id, sizeof id, "input_number.coffee_panel_%s_cups", MT_KEY[t]);
        cJSON *m = service("input_number", "set_value");
        cJSON_AddStringToObject(cJSON_AddObjectToObject(m, "target"), "entity_id", id);
        cJSON_AddNumberToObject(cJSON_AddObjectToObject(m, "service_data"), "value", M.cups_total);
        if (hub_ha_call(m, K_CALL) < 0) return false;
    }
    snprintf(id, sizeof id, "input_datetime.coffee_panel_%s_last", MT_KEY[t]);
    cJSON *m = service("input_datetime", "set_datetime");
    cJSON_AddStringToObject(cJSON_AddObjectToObject(m, "target"), "entity_id", id);
    cJSON_AddNumberToObject(cJSON_AddObjectToObject(m, "service_data"), "timestamp", (double)now);
    return hub_ha_call(m, K_CALL) >= 0;
}

static bool brewing(void) { return !strncmp(M.status, "Brewing ", 8) || !strcmp(M.status, "Making Hot Water"); }

/* ---- one drink at a time: the panel sequences a drink and keeps M.script_busy while it is in flight ----
   SQ_HEAT: the machine was Off; power was switched on and the drink waits for Idle (2 min at most).
   SQ_SELECT: a "select_*" button was pressed; Play/Pause follows once the machine shows the selection.
   SQ_PRESSED: the start was pressed; busy until the status shows Brewing / Making, or 30 s without it.
   SQ_BREWING: busy until the status leaves Brewing / Making. */
typedef enum { SQ_NONE, SQ_HEAT, SQ_SELECT, SQ_PRESSED, SQ_BREWING } sq_t;
static struct { sq_t ph; recipe_t r; int64_t since_ms; } Q;

static void q_set(sq_t ph)
{
    Q.ph = ph;
    Q.since_ms = model_now_ms();
    M.script_busy = ph != SQ_NONE;
    model_dirty();
}

static void q_fail(const char *why)
{
    q_set(SQ_NONE);
    model_alert(why);
}

static bool call(cJSON *m) { return m && hub_ha_call(m, K_CALL) >= 0; }

/* presses the recipe's start button: SQ_SELECT or SQ_PRESSED; false if it could not be sent */
static bool q_start(recipe_t r)
{
    erole_t role = (erole_t)(ER_START_0 + r);
    if (!call(press(role))) return false;
    Q.r = r;
    q_set(roles_is_select(role) ? SQ_SELECT : SQ_PRESSED);
    return true;
}

void hub_coffee_tick(void)
{
    model_lock();
    if (Q.ph == SQ_NONE) goto out;
    if (model_demo()) { /* demo mode took over: the simulated machine owns script_busy */
        Q.ph = SQ_NONE;
        goto out;
    }
    status_view_t sv;
    status_view(M.status, M.link_up, &sv);
    int64_t el = model_now_ms() - Q.since_ms;
    bool waiting = Q.ph == SQ_HEAT || Q.ph == SQ_SELECT; /* nothing started on the machine yet */
    if (!M.link_up) {
        if (waiting) q_fail("The connection was lost before the drink started.");
        else q_set(SQ_NONE);
        goto out;
    }
    if (waiting && sv.st == MS_PROBLEM) {
        char why[72]; /* status text (39) + the sentence (28) + NUL */
        snprintf(why, sizeof why, "%s: the drink was not started.", sv.text);
        q_fail(why);
        goto out;
    }
    if (waiting && (!S.controls || settings_controls_locked())) { /* turned off while the drink waited */
        q_fail("The controls were turned off: the drink was not started.");
        goto out;
    }
    switch (Q.ph) {
    case SQ_HEAT:
        if (sv.st == MS_IDLE) {
            if (!q_start(Q.r)) q_fail("The drink could not be sent.");
        } else if (el >= HEAT_TIMEOUT_MS) {
            q_fail("The machine did not get ready in 2 minutes.");
        }
        break;
    case SQ_SELECT:
        if (sv.st == MS_SELECTED && sv.recipe != Q.r) { /* someone picked another drink at the machine */
            q_fail("Another drink was selected at the machine.");
        } else if (sv.st == MS_SELECTED) {
            if (call(press(ER_PLAY_PAUSE))) q_set(SQ_PRESSED);
            else q_fail("The drink could not be sent.");
        } else if (sv.st == MS_BREWING) {
            q_set(SQ_BREWING);
        } else if (el >= SELECT_TIMEOUT_MS) {
            q_fail("The machine did not select the drink.");
        }
        break;
    case SQ_PRESSED:
        if (sv.st == MS_BREWING) q_set(SQ_BREWING);
        else if (sv.st == MS_OFF || el >= BREW_TIMEOUT_MS) q_set(SQ_NONE); /* no brew: free for the next drink */
        break;
    case SQ_BREWING:
        if (sv.st != MS_BREWING) q_set(SQ_NONE);
        break;
    default: break;
    }
out:
    model_unlock();
}

/* Commands go straight to the machine's entities through HA: button.press, switch.turn_on / turn_off. With
   S.controls off the panel only shows the data: drinks, power, maintenance done and Stop are dropped here (the UI
   refuses them as offline); chart fetches still go out. */
bool hub_coffee_send(const coffee_cmd_t *c)
{
    if (model_demo()) return false; /* demo mode: nothing reaches Home Assistant */
    if ((!S.controls || settings_controls_locked()) && c->type != CMD_FETCH_CHART) {
        printf("coffee: controls off, command %d not sent\n", (int)c->type);
        return false;
    }
    model_lock();
    bool ok = false;
    cJSON *m = NULL;
    int kind = K_CALL;
    status_view_t sv;
    status_view(M.status, M.link_up, &sv);
    if (!M.link_up) goto out;
    switch (c->type) {
    case CMD_DRINK:
        if (c->arg < 0 || c->arg >= RC_COUNT || !M.rc_avail[c->arg] || Q.ph != SQ_NONE) break; /* one at a time */
        if (sv.st == MS_OFF) { /* power on, then the drink once the machine is ready (hub_coffee_tick) */
            if (!M.can_power || !call(switch_set(ER_POWER, true))) break;
            Q.r = (recipe_t)c->arg;
            q_set(SQ_HEAT);
            ok = true;
        } else if (sv.st == MS_IDLE) {
            ok = q_start((recipe_t)c->arg);
        }
        goto out;
    case CMD_POWER:
        /* the confirmed target only, never a toggle: nothing is sent when the machine is already there */
        if (!M.can_power || !power_target_ok(sv.st, c->arg)) break;
        /* the pending drink is dropped; a press not yet brewing is over too (the machine goes off) */
        if (Q.ph == SQ_HEAT || Q.ph == SQ_SELECT || Q.ph == SQ_PRESSED) q_set(SQ_NONE);
        m = switch_set(ER_POWER, c->arg != 0);
        break;
    case CMD_MAINT_DONE:
        if (c->arg < 0 || c->arg >= MT_COUNT) break;
        if (coffee_local_store()) { /* no package: the local store keeps maintenance */
            ok = time(NULL) >= CLOCK_OK;
            store_maint_done((mtask_t)c->arg, time(NULL)); /* alerts when the clock is unknown */
            goto out;
        }
        ok = maint_done((mtask_t)c->arg);
        goto out;
    case CMD_STOP:
        if (!M.can_stop || !brewing()) break;
        m = press(ER_PLAY_PAUSE);
        break;
    case CMD_FETCH_CHART: {
        time_t now = time(NULL);
        if (coffee_local_store()) { /* the local store keeps the charts in the model */
            ok = true;
            goto out;
        }
        if (c->arg < 0 || c->arg >= PER_COUNT || now < CLOCK_OK) break; /* clock unknown: the next refresh retries */
        m = chart_msg((period_t)c->arg, now);
        kind = K_STATS_7D + c->arg;
        break;
    }
    }
    if (m) ok = hub_ha_call(m, kind) >= 0; /* takes m in every case */
out:
    model_unlock();
    return ok;
}

static void ha_start(void) {} /* the link itself is started by net.c once Wi-Fi is up (hub_ha_start) */

const backend_t BACKEND_HA = {.name = "ha", .start = ha_start, .send = hub_coffee_send, .has_history = coffee_has_package,
                              .discovery_json = ha_disc_json};

void hub_coffee_start(void)
{
    model_lock();
    if (model_demo()) { /* the network came up after demo mode started: keep the simulated machine */
        model_unlock();
        return;
    }
    /* the component has no 2x action: the 2x roles exist only when the user maps such buttons */
    M.rc_avail[RC_ESPRESSO_2X] = M.rc_avail[RC_COFFEE_2X] = false;
    Q.ph = SQ_NONE;
    backend_select(&BACKEND_HA);
    model_unlock();
    model_dirty();
    /* the timeouts of a drink in flight: the link's task ticks every second (coffee_on_second), status changes too */
}
