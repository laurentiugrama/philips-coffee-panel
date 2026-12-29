/* Coffee panel model: state, capabilities, status mapping, drink guard, maintenance, chart.
 * Pure C except model.c / demo.c device branches (compile-guarded by ESP_PLATFORM). */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>
#include "cJSON.h"

typedef enum { DR_ESPRESSO, DR_COFFEE, DR_AMERICANO, DR_CAPPUCCINO, DR_LATTE, DR_HOT_WATER, DR_COUNT } drink_t;
typedef enum {
    RC_ESPRESSO, RC_ESPRESSO_2X, RC_COFFEE, RC_COFFEE_2X, RC_AMERICANO, RC_CAPPUCCINO, RC_LATTE, RC_HOT_WATER,
    RC_COUNT, RC_NONE = -1
} recipe_t;
/* "espresso","espresso_2x","coffee","coffee_2x","americano","cappuccino","latte_macchiato","hot_water" */
extern const char *const RECIPE_KEY[RC_COUNT];
/* "espresso","2× espresso","coffee","2× coffee","americano","cappuccino","latte macchiato","hot water" */
extern const char *const RECIPE_NAME[RC_COUNT];
extern const int RECIPE_CUPS[RC_COUNT];          /* 1,2,1,2,1,1,1,1 */
extern const int RECIPE_USUAL_S[RC_COUNT];       /* typical brew time in s */
/* "espresso","coffee","americano","cappuccino","latte_macchiato","hot_water": the <drink> of the HA package ids */
extern const char *const DRINK_KEY[DR_COUNT];
drink_t recipe_drink(recipe_t r);
recipe_t drink_recipe(drink_t d, bool twice);    /* the 1x or 2x recipe of a drink; RC_NONE if it has no 2x */

typedef enum { MS_OFFLINE, MS_OFF, MS_IDLE, MS_RINSING, MS_HEATING, MS_SELECTED, MS_BREWING, MS_PROBLEM } mstate_t;
typedef enum { DOT_GREY, DOT_GREEN, DOT_AMBER, DOT_RED } dot_t;
typedef struct { mstate_t st; recipe_t recipe; char text[40]; dot_t dot; bool pulse; bool red_text; } status_view_t;
void status_view(const char *ha_state, bool link_up, status_view_t *out);

typedef enum { G_OK, G_OK_POWER_ON, G_OFFLINE, G_BUSY, G_RINSING, G_HEATING, G_SELECTED, G_BREWING, G_PROBLEM } guard_t;
/* reason: NULL for G_OK; for G_PROBLEM it points into sv->text. */
guard_t drink_guard(const status_view_t *sv, bool script_busy, const char **reason);

typedef enum { MT_GREASE, MT_AQUACLEAN, MT_DESCALE, MT_COUNT } mtask_t;
extern const char *const MT_KEY[MT_COUNT];   /* "grease","aquaclean","descale": the HA package ids */
extern const char *const MT_LABEL[MT_COUNT]; /* "Brew group grease","AquaClean filter","Descaling" */
typedef enum { ML_UNSET, ML_OK, ML_SOON, ML_DUE, ML_LIGHT } mlevel_t;
typedef struct { bool logged; double last_ts; double cups_at; } mtask_in_t;
typedef struct { mlevel_t level; int pct; double r; bool has_r; char short_txt[28]; char detail[44]; } mtask_out_t;
void maint_compute(mtask_t t, const mtask_in_t *in, double now, double cups_total, int month_cups, int mday, mtask_out_t *out);
int maint_next(const mtask_out_t out[MT_COUNT]);           /* highest r among logged tasks with has_r, -1 if none */
void fmt_ago(char *buf, size_t n, double seconds);        /* "just now","12 min ago","3 h ago","yesterday","21 days ago","2 months ago"; "—" if seconds < 0 */

typedef enum { PER_7D, PER_30D, PER_12M, PER_COUNT } period_t;
/* oldest first; last = today / this month. Counts per day or month fit 16 bits (chart_build clamps). */
typedef struct { int n; int16_t v[30][DR_COUNT]; int8_t label[30]; bool valid; } chart_t;
static inline int16_t clamp16(int v) { return (int16_t)(v < 0 ? 0 : v > INT16_MAX ? INT16_MAX : v); } /* a bar */
/* stats: HA statistics_during_period result object; now: local time; today/month live counts fill the last bar */
void chart_build(chart_t *c, period_t p, const cJSON *stats, const char *const stat_ids[DR_COUNT], time_t now, const int live[DR_COUNT]);
int chart_axis_max(const chart_t *c);                     /* rounded max: 5, 10, 15, 20, 30, 40, 50, 75, 100, then x10 steps */

typedef struct {
    bool link_up, snapshot;                 /* snapshot: first full state received */
    char status[48]; double status_changed; /* epoch s */
    bool script_busy;
    int today[DR_COUNT], month[DR_COUNT], total[DR_COUNT]; double total_changed[DR_COUNT];
    /* epoch s of the last counted drink from the HA package (input_datetime.coffee_panel_last_counted_at), 0 = not
       known: then the latest total_changed is the time. A counter's own last change also moves on an HA restart. */
    double last_drink_ts;
    double cups_total;
    mtask_in_t maint[MT_COUNT];
    chart_t chart[PER_COUNT]; int64_t chart_ms[PER_COUNT];
    /* capabilities: what the machine can do, from its entities (or the demo) */
    bool rc_avail[RC_COUNT]; bool can_power, can_stop;
    int8_t tiles[4];                        /* the Home tiles in order: drink ids, -1 for none */
    int n_tiles;
    char alert[64]; uint8_t alert_n;        /* a backend's message for the user; alert_n counts them (model_alert) */
} coffee_t;
extern coffee_t M;
void model_init(void); void model_lock(void); void model_unlock(void);
void model_dirty(void); bool model_take_dirty(void); int64_t model_now_ms(void);
void model_alert(const char *msg);  /* model lock held: the UI shows msg once (e.g. a drink that did not start) */

/* Capabilities. A drink is available when its 1x recipe is. */
bool drink_avail(drink_t d);
void caps_set_all(int n_drinks);  /* 4: espresso, coffee, cappuccino, hot water + both 2x; 3: espresso, coffee, hot
                                     water; 2: espresso, coffee; 6: every recipe. Power and Stop on. Recomputes tiles. */
void caps_default_tiles(void);    /* M.tiles: the first 4 available drinks, in drink order */
/* M.tiles from a wanted order (e.g. settings): available drinks of `want` in order, no repeats; the defaults when
   none of them is available or want is NULL. */
void caps_apply_tiles(const int8_t want[4]);

typedef enum { CMD_DRINK, CMD_POWER, CMD_MAINT_DONE, CMD_STOP, CMD_FETCH_CHART } cmd_type_t;
/* arg: recipe_t, mtask_t or period_t; CMD_POWER: the confirmed target, 1 = on, 0 = off (sent only when the machine
   is not in that state yet, so a tap never sends the opposite of what was confirmed) */
typedef struct { cmd_type_t type; int arg; } coffee_cmd_t;
/* the power target the machine is not in yet: on only from Off, off from any other known status */
static inline bool power_target_ok(mstate_t st, int on) { return st != MS_OFFLINE && (st == MS_OFF) == (on != 0); }
typedef bool (*coffee_sender_t)(const coffee_cmd_t *c);      /* false: not sent (link down) */
void model_set_sender(coffee_sender_t s);
bool coffee_send(const coffee_cmd_t *c);
/* demo.c: sample data and scenes when the panel has no network config; console "demo <scene>", "demo mode" */
void mock_start(void); bool mock_console(const char *cmd, const char *a);
bool demo_caps(int n_drinks);     /* console "demo caps 4|3|2": the machine's drink set; false for another n */
/* Demo mode: the panel simulates the machine (drinks, power, Stop, maintenance) on the data it shows; nothing goes to
   the machine and backend updates are ignored until the panel restarts. */
void demo_start(void); bool model_demo(void); void model_set_demo(bool on);
void mock_tick(void);   /* advances the "cycle" demo; called by a timer on the device, by tests on the host */
