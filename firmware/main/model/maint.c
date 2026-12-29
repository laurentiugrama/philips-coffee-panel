/* Maintenance rules: when each task is due, from days and cups since it was last done (design §5.3). */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "coffee.h"
#include "settings.h"

const char *const MT_KEY[MT_COUNT]   = {"grease", "aquaclean", "descale"};
const char *const MT_LABEL[MT_COUNT] = {"Brew group grease", "AquaClean filter", "Descaling"};

#define TIME_OK_EPOCH 1577836800.0   /* 2020-01-01: earlier means SNTP has not set the clock yet */
#define DAY 86400.0

void fmt_ago(char *buf, size_t n, double sec)
{
    if (!(sec >= 0)) { snprintf(buf, n, "—"); return; }
    long days = (long)(sec / DAY);
    if (sec < 60) snprintf(buf, n, "just now");
    else if (sec < 3600) snprintf(buf, n, "%d min ago", (int)(sec / 60));
    else if (sec < DAY) snprintf(buf, n, "%d h ago", (int)(sec / 3600));
    else if (sec < 2 * DAY) snprintf(buf, n, "yesterday");
    else if (days < 60) snprintf(buf, n, "%ld days ago", days);
    else snprintf(buf, n, "%ld months ago", days / 30);
}

/* Grease and AquaClean show whole days up to a year; only the descaling row uses months. */
static void ago_days(char *buf, size_t n, double sec)
{
    if (sec >= 2 * DAY) snprintf(buf, n, "%ld days ago", (long)(sec / DAY));
    else fmt_ago(buf, n, sec);
}

static void unknown(mtask_out_t *o, const char *shorttxt, const char *detail)
{
    o->level = ML_UNSET;
    snprintf(o->short_txt, sizeof o->short_txt, "%s", shorttxt);
    snprintf(o->detail, sizeof o->detail, "%s", detail);
}

void maint_compute(mtask_t t, const mtask_in_t *in, double now, double cups_total, int month_cups, int mday, mtask_out_t *o)
{
    memset(o, 0, sizeof *o);
    if (!in->logged) { unknown(o, "not logged", "tap once done"); return; }
    if (!(now >= TIME_OK_EPOCH)) { unknown(o, "—", "—"); return; }

    double elapsed = now - in->last_ts;
    if (elapsed < 0) elapsed = 0;
    double days = elapsed / DAY;
    char ago[24];
    if (t == MT_DESCALE) {
        fmt_ago(ago, sizeof ago, elapsed);
        o->level = ML_LIGHT;
        snprintf(o->short_txt, sizeof o->short_txt, "when light is on");
        snprintf(o->detail, sizeof o->detail, "%s", ago);
        return;
    }

    double since = cups_total - in->cups_at;
    if (since < 0) since = 0;
    if (since > 2e9) since = 2e9;
    /* intervals from the settings (web settings, defaults 60/30 days, 90 days or 600 cups) */
    int interval = S.grease_days ? S.grease_days : 60;
    double limit = 0;
    if (t == MT_GREASE) {
        if (mday < 1) mday = 1;
        if ((double)month_cups / mday > 10.0) interval = S.grease_days_heavy ? S.grease_days_heavy : 30;
    } else {
        interval = S.aqua_days ? S.aqua_days : 90;
        limit = S.aqua_cups ? S.aqua_cups : 600;
    }
    double rd = days / interval, rc = limit > 0 ? since / limit : 0;
    bool by_cups = rc > rd;
    o->r = by_cups ? rc : rd;
    o->has_r = true;
    int pct = (int)lround(o->r * 100.0);
    o->pct = pct < 4 ? 4 : pct > 100 ? 100 : pct;

    long left = by_cups ? (long)ceil(limit - since) : interval - (long)days;
    const char *unit = by_cups ? "cups" : left == 1 ? "day" : "days";
    if (o->r >= 1.0) {
        o->level = ML_DUE;
        snprintf(o->short_txt, sizeof o->short_txt, "overdue");
    } else if (o->r >= 0.8) {
        o->level = ML_SOON;
        snprintf(o->short_txt, sizeof o->short_txt, "soon · %ld %s", left, unit);
    } else {
        o->level = ML_OK;
        if (!by_cups && left <= 1) snprintf(o->short_txt, sizeof o->short_txt, "tomorrow");
        else snprintf(o->short_txt, sizeof o->short_txt, "in %ld %s", left, unit);
    }

    ago_days(ago, sizeof ago, elapsed);
    if (t == MT_GREASE) snprintf(o->detail, sizeof o->detail, "%s · %.0f cups", ago, since);
    else snprintf(o->detail, sizeof o->detail, "%s · %.0f / %.0f", ago, since, limit);
}

int maint_next(const mtask_out_t out[MT_COUNT])
{
    int best = -1;
    for (int i = 0; i < MT_COUNT; i++)
        if (out[i].level != ML_UNSET && out[i].has_r && (best < 0 || out[i].r > out[best].r)) best = i;
    return best;
}
