/* Machine status text -> state, header text, dot; drink start guard. */
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include "coffee.h"

static const struct { const char *ha; recipe_t r; } HA_DRINKS[] = {
    {"espresso", RC_ESPRESSO}, {"2x espresso", RC_ESPRESSO_2X},
    {"coffee", RC_COFFEE}, {"2x coffee", RC_COFFEE_2X},
    {"americano", RC_AMERICANO}, {"cappuccino", RC_CAPPUCCINO},
    {"latte macchiato", RC_LATTE}, {"hot water", RC_HOT_WATER},
};

static recipe_t parse_recipe(const char *name)
{
    for (size_t i = 0; i < sizeof HA_DRINKS / sizeof HA_DRINKS[0]; i++)
        if (!strcasecmp(name, HA_DRINKS[i].ha)) return HA_DRINKS[i].r;
    return RC_NONE;
}

/* Copies s to out (size n), cutting at a UTF-8 boundary, first letter upper-cased. */
static void set_text(char *out, size_t n, const char *s, bool cap)
{
    size_t len = strlen(s), cut = len < n - 1 ? len : n - 1;
    if (cut < len) while (cut > 0 && ((unsigned char)s[cut] & 0xC0) == 0x80) cut--;
    memcpy(out, s, cut);
    out[cut] = 0;
    if (cap && out[0] >= 'a' && out[0] <= 'z') out[0] = (char)(out[0] - 'a' + 'A');
}

static void finish(status_view_t *o, mstate_t st, const char *text, dot_t dot, bool pulse, bool red)
{
    o->st = st; o->dot = dot; o->pulse = pulse; o->red_text = red;
    set_text(o->text, sizeof o->text, text, false);
}

void status_view(const char *ha_state, bool link_up, status_view_t *o)
{
    const char *s = ha_state ? ha_state : "";
    char tmp[96];
    memset(o, 0, sizeof *o);
    o->recipe = RC_NONE;

    if (!link_up || !*s || !strcasecmp(s, "unavailable") || !strcasecmp(s, "unknown")) {
        finish(o, MS_OFFLINE, "Offline", DOT_GREY, false, false); return;
    }
    if (!strcasecmp(s, "Off"))  { finish(o, MS_OFF, "Off", DOT_GREY, false, false); return; }
    if (!strcasecmp(s, "Idle")) { finish(o, MS_IDLE, "Ready", DOT_GREEN, false, false); return; }
    if (!strcasecmp(s, "Cleaning"))  { finish(o, MS_RINSING, "Rinsing", DOT_AMBER, true, false); return; }
    if (!strcasecmp(s, "Preparing")) { finish(o, MS_HEATING, "Heating up", DOT_AMBER, true, false); return; }
    if (!strcasecmp(s, "Water empty")) { finish(o, MS_PROBLEM, "Water tank empty", DOT_RED, false, true); return; }
    if (!strcasecmp(s, "Waste container warning")) { finish(o, MS_PROBLEM, "Empty the grounds", DOT_RED, false, true); return; }
    if (!strcasecmp(s, "Error")) { finish(o, MS_PROBLEM, "Error", DOT_RED, false, true); return; }
    if (!strcasecmp(s, "Internal Error")) { finish(o, MS_PROBLEM, "Internal error", DOT_RED, false, true); return; }

    const char *drink = NULL;
    if (!strncasecmp(s, "Brewing ", 8)) drink = s + 8;
    else if (!strncasecmp(s, "Making ", 7)) drink = s + 7;
    if (drink) {
        o->recipe = parse_recipe(drink);
        snprintf(tmp, sizeof tmp, "%s…", *drink ? (o->recipe != RC_NONE ? RECIPE_NAME[o->recipe] : drink) : "Brewing");
        o->st = MS_BREWING; o->dot = DOT_AMBER; o->pulse = true;
        set_text(o->text, sizeof o->text, tmp, true);
        return;
    }

    size_t len = strlen(s);
    if (len > 9 && !strcasecmp(s + len - 9, " selected")) {
        snprintf(tmp, sizeof tmp, "%.*s", (int)(len - 9), s);
        o->recipe = parse_recipe(tmp);
        o->st = MS_SELECTED; o->dot = DOT_AMBER;
        if (o->recipe != RC_NONE) {
            snprintf(tmp, sizeof tmp, "%s selected", RECIPE_NAME[o->recipe]);
            set_text(o->text, sizeof o->text, tmp, true);
        } else {
            set_text(o->text, sizeof o->text, s, false);   /* "Steam selected" as the machine says it */
        }
        return;
    }

    /* A status the panel does not know: show it, refuse drinks. */
    o->st = MS_PROBLEM; o->dot = DOT_AMBER;
    set_text(o->text, sizeof o->text, s, true);
}

guard_t drink_guard(const status_view_t *sv, bool script_busy, const char **reason)
{
    const char *dummy;
    if (!reason) reason = &dummy;
    *reason = NULL;
    switch (sv->st) {
    case MS_OFFLINE:  *reason = "The machine is offline."; return G_OFFLINE;
    case MS_RINSING:  *reason = "The machine is rinsing. Try again when it's ready."; return G_RINSING;
    case MS_HEATING:  *reason = "The machine is heating up. Try again when it's ready."; return G_HEATING;
    case MS_SELECTED: *reason = "A drink is selected on the machine. Finish or cancel it there first."; return G_SELECTED;
    case MS_BREWING:  *reason = "The machine is already making a drink."; return G_BREWING;
    case MS_PROBLEM:  *reason = sv->text; return G_PROBLEM;
    default: break;
    }
    if (script_busy) { *reason = "The machine is already making a drink."; return G_BUSY; }
    if (sv->st == MS_OFF) { *reason = "The machine will turn on and heat up first."; return G_OK_POWER_ON; }
    return G_OK;
}
