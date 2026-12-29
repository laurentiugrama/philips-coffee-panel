/* Statistics chart: bucket HA statistics rows by local calendar day / month. */
#include <math.h>
#include <string.h>
#include "coffee.h"

/* Local-date key of a slot: yyyymmdd for days, yyyymm for months. */
static int key_of(const struct tm *t, bool month) { return (t->tm_year + 1900) * 10000 + (t->tm_mon + 1) * 100 + (month ? 0 : t->tm_mday); }

void chart_build(chart_t *c, period_t p, const cJSON *stats, const char *const stat_ids[DR_COUNT], time_t now, const int live[DR_COUNT])
{
    bool month = p == PER_12M;
    int n = p == PER_7D ? 7 : p == PER_30D ? 30 : 12;
    int keys[30];
    memset(c, 0, sizeof *c);
    c->n = n;

    struct tm base;
    localtime_r(&now, &base);
    for (int i = 0; i < n; i++) {
        struct tm t = base;               /* step in calendar units, never in 86400 s */
        t.tm_hour = 12; t.tm_min = 0; t.tm_sec = 0; t.tm_isdst = -1;
        if (month) { t.tm_mday = 1; t.tm_mon -= n - 1 - i; }
        else t.tm_mday -= n - 1 - i;
        time_t tt = mktime(&t);
        struct tm r;
        localtime_r(&tt, &r);
        keys[i] = key_of(&r, month);
        c->label[i] = (int8_t)(month ? r.tm_mon + 1 : r.tm_mday);
    }

    if (cJSON_IsObject(stats)) {
        for (int d = 0; d < DR_COUNT; d++) {
            const cJSON *rows = stat_ids ? cJSON_GetObjectItemCaseSensitive(stats, stat_ids[d]) : NULL;
            const cJSON *row;
            cJSON_ArrayForEach(row, rows) {
                const cJSON *start = cJSON_GetObjectItemCaseSensitive(row, "start");
                const cJSON *chg = cJSON_GetObjectItemCaseSensitive(row, "change");
                if (!cJSON_IsNumber(start) || !cJSON_IsNumber(chg)) continue;
                time_t ts = (time_t)(start->valuedouble / 1000.0);
                struct tm lt;
                localtime_r(&ts, &lt);
                int k = key_of(&lt, month);
                for (int i = 0; i < n - 1; i++) {      /* the last bar is the live count */
                    if (keys[i] != k) continue;
                    double add = round(chg->valuedouble);
                    if (add > 0) c->v[i][d] = (int16_t)fmin(c->v[i][d] + add, INT16_MAX);
                    break;
                }
            }
        }
        c->valid = true;
    }
    for (int d = 0; d < DR_COUNT; d++) c->v[n - 1][d] = (int16_t)(live ? (live[d] < INT16_MAX ? live[d] : INT16_MAX) : 0);
}

int chart_axis_max(const chart_t *c)
{
    int mx = 0;
    for (int i = 0; i < c->n; i++) {
        int s = 0;
        for (int d = 0; d < DR_COUNT; d++) s += c->v[i][d];
        if (s > mx) mx = s;
    }
    static const int steps[] = {5, 10, 15, 20, 30, 40, 50, 75, 100};
    for (size_t i = 0; i < sizeof steps / sizeof steps[0]; i++)
        if (mx <= steps[i]) return steps[i];
    return (mx + 9) / 10 * 10;
}
