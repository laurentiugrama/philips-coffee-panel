/* Local store: counting rule, rollover, blobs, maintenance. NVS is an in-memory map. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "coffee.h"
#include "store.h"

/* ---- in-memory NVS ---- */
static struct { char key[16]; uint8_t val[512]; size_t n; } s_kv[8];
static int s_writes;

static int kv_find(const char *key)
{
    for (int i = 0; i < 8; i++)
        if (!strcmp(s_kv[i].key, key)) return i;
    return -1;
}
bool store_nvs_get(const char *key, void *buf, size_t *n)
{
    int i = kv_find(key);
    if (i < 0 || s_kv[i].n > *n) return false;
    memcpy(buf, s_kv[i].val, *n = s_kv[i].n);
    return true;
}
void store_nvs_set(const char *key, const void *buf, size_t n)
{
    int i = kv_find(key);
    if (i < 0) i = kv_find("");
    assert(i >= 0 && n <= sizeof s_kv[i].val);
    snprintf(s_kv[i].key, sizeof s_kv[i].key, "%s", key);
    memcpy(s_kv[i].val, buf, s_kv[i].n = n);
    s_writes++;
}
void store_nvs_commit(void) {}

/* ---- helpers ---- */
static int64_t s_ms;
static time_t s_now;

static time_t local(int y, int mon, int d, int h, int min)
{
    struct tm t = {.tm_year = y - 1900, .tm_mon = mon - 1, .tm_mday = d, .tm_hour = h, .tm_min = min, .tm_isdst = -1};
    return mktime(&t);
}
static void reboot(void)
{
    model_init();
    store_init();
}
static void fresh(void)
{
    memset(s_kv, 0, sizeof s_kv);
    s_writes = 0;
    s_now = local(2026, 6, 10, 9, 0);
    reboot();
}
/* the status, then `secs` in it */
static void st(const char *status, int secs)
{
    store_on_status(status, s_ms, s_now);
    s_ms += secs * 1000LL;
    s_now += secs;
}
static void brew(const char *status)
{
    st("Idle", 5);
    st(status, 40);
    st("Idle", 5);
}
static void check(drink_t d, int today, int month, int total)
{
    if (M.today[d] != today || M.month[d] != month || M.total[d] != total) {
        fprintf(stderr, "drink %d: today %d month %d total %d, want %d %d %d\n",
                d, M.today[d], M.month[d], M.total[d], today, month, total);
        abort();
    }
}

static void test_store_count(void)
{
    fresh();
    brew("Brewing 2x Espresso");
    check(DR_ESPRESSO, 2, 2, 2);
    assert(M.cups_total == 2 && M.total_changed[DR_ESPRESSO] > 0);
    assert(M.chart[PER_7D].valid && M.chart[PER_7D].n == 7 && M.chart[PER_7D].v[6][DR_ESPRESSO] == 2);
    assert(M.chart[PER_30D].v[29][DR_ESPRESSO] == 2 && M.chart[PER_30D].label[29] == 10);
    assert(M.chart[PER_12M].v[11][DR_ESPRESSO] == 2 && M.chart[PER_12M].label[11] == 6);
    assert(s_writes == 3); /* cnt, d30, m12: one write each per drink */

    brew("Brewing 2x Americano");
    check(DR_AMERICANO, 2, 2, 2);
    brew("Brewing Coffee");
    brew("Brewing Cappuccino");
    brew("Brewing Latte Macchiato");
    brew("Making Hot Water");
    check(DR_COFFEE, 1, 1, 1);
    check(DR_CAPPUCCINO, 1, 1, 1);
    check(DR_LATTE, 1, 1, 1);
    check(DR_HOT_WATER, 1, 1, 1);
    assert(M.cups_total == 8);

    reboot();
    assert(M.total[DR_ESPRESSO] == 2 && M.cups_total == 8);
    store_on_status("Idle", s_ms, s_now); /* clock known: today's counts come back */
    check(DR_ESPRESSO, 2, 2, 2);
}

static void test_store_stop_short(void)
{
    fresh();
    st("Brewing Coffee", 8);
    st("Idle", 5);
    check(DR_COFFEE, 0, 0, 0);
    st("Brewing Coffee", 10);
    st("Idle", 5);
    check(DR_COFFEE, 1, 1, 1);
}

static void test_store_exit(void)
{
    fresh();
    st("Brewing Coffee", 40);
    st("unavailable", 5);
    st("Idle", 5);
    st("Brewing Coffee", 40);
    st("unknown", 5);
    st("Brewing Coffee", 40);
    st("", 5);
    check(DR_COFFEE, 0, 0, 0);
    /* brewing -> another brewing state: the first is not counted */
    st("Brewing Espresso", 40);
    st("Brewing Cappuccino", 40);
    st("Idle", 5);
    check(DR_ESPRESSO, 0, 0, 0);
    check(DR_CAPPUCCINO, 1, 1, 1);
    /* repeated calls with the same status do not restart the brew time */
    st("Brewing Espresso", 6);
    st("Brewing Espresso", 6);
    st("Off", 5);
    check(DR_ESPRESSO, 1, 1, 1);
}

static void test_store_resume(void)
{
    fresh();
    st("Brewing Coffee", 40);
    st("Water empty", 30);
    st("Brewing Coffee", 20);
    st("Idle", 5);
    check(DR_COFFEE, 1, 1, 1);
    st("Brewing Coffee", 40); /* after Idle the next one counts */
    st("Water empty", 30);
    check(DR_COFFEE, 2, 2, 2);
    st("Off", 5); /* Off also ends it */
    st("Brewing Coffee", 40);
    st("Water empty", 300);
    check(DR_COFFEE, 3, 3, 3);
    st("Brewing Coffee", 40); /* more than 5 minutes later: counts */
    st("Idle", 5);
    check(DR_COFFEE, 4, 4, 4);
}

static void test_store_clock_unknown(void)
{
    fresh();
    s_now = 1000; /* 1970 */
    brew("Brewing Coffee");
    check(DR_COFFEE, 0, 0, 0);
    assert(s_writes == 0 && !M.chart[PER_7D].valid);
    store_maint_done(MT_GREASE, s_now);
    assert(!M.maint[MT_GREASE].logged && s_writes == 0);
}

static void test_store_rollover(void)
{
    fresh();
    s_now = local(2026, 10, 24, 23, 50);
    brew("Brewing Coffee");
    int writes = s_writes;

    /* DST: 2026-10-25 lasts 25 h and stays one day */
    s_now = local(2026, 10, 25, 0, 1);
    st("Idle", 0);
    check(DR_COFFEE, 0, 1, 1);
    assert(M.chart[PER_7D].v[5][DR_COFFEE] == 1 && M.chart[PER_7D].label[6] == 25);
    assert(s_writes == writes); /* a rollover alone writes nothing */
    brew("Brewing Coffee");
    s_now = local(2026, 10, 25, 23, 50);
    brew("Brewing Coffee");
    check(DR_COFFEE, 2, 3, 3);
    assert(M.chart[PER_30D].v[28][DR_COFFEE] == 1);
    s_now = local(2026, 10, 26, 0, 1);
    st("Idle", 0);
    check(DR_COFFEE, 0, 3, 3);
    assert(M.chart[PER_30D].v[28][DR_COFFEE] == 2 && M.chart[PER_30D].v[27][DR_COFFEE] == 1);

    /* new month, after a reboot */
    reboot();
    s_now = local(2026, 11, 1, 8, 0);
    st("Idle", 0);
    check(DR_COFFEE, 0, 0, 3);
    assert(M.chart[PER_12M].v[10][DR_COFFEE] == 3 && M.chart[PER_12M].label[10] == 10);
    assert(M.chart[PER_30D].v[22][DR_COFFEE] == 2); /* Oct 25, 7 days back */

    /* a year later everything has left the history */
    s_now = local(2027, 12, 1, 8, 0);
    st("Idle", 0);
    for (int i = 0; i < 12; i++) assert(M.chart[PER_12M].v[i][DR_COFFEE] == 0);
    for (int i = 0; i < 30; i++) assert(M.chart[PER_30D].v[i][DR_COFFEE] == 0);
    assert(M.total[DR_COFFEE] == 3);
}

static void test_store_crc(void)
{
    static const char *const KEYS[] = {"cnt", "d30", "m12", "mnt"};
    for (int k = 0; k < 4; k++) {
        for (int how = 0; how < 2; how++) {
            fresh();
            brew("Brewing Coffee");
            store_maint_done(MT_GREASE, s_now);
            int i = kv_find(KEYS[k]);
            assert(i >= 0);
            if (how) s_kv[i].n -= 3; /* truncated */
            else s_kv[i].val[6] ^= 0x40;
            reboot();
            store_on_status("Idle", s_ms, s_now);
            assert(M.total[DR_COFFEE] == (k == 0 ? 0 : 1));
            assert(M.today[DR_COFFEE] == (k == 1 ? 0 : 1));
            assert(M.month[DR_COFFEE] == (k == 2 ? 0 : 1));
            assert(M.maint[MT_GREASE].logged == (k != 3));
        }
    }
}

static void test_store_maint(void)
{
    fresh();
    brew("Brewing 2x Coffee");
    time_t t = s_now;
    int writes = s_writes;
    store_maint_done(MT_AQUACLEAN, t);
    assert(s_writes == writes + 1);
    assert(M.maint[MT_AQUACLEAN].logged && M.maint[MT_AQUACLEAN].last_ts == (double)t && M.maint[MT_AQUACLEAN].cups_at == 2);
    reboot();
    assert(M.maint[MT_AQUACLEAN].logged && M.maint[MT_AQUACLEAN].last_ts == (double)t && M.maint[MT_AQUACLEAN].cups_at == 2);
    assert(!M.maint[MT_DESCALE].logged);
}

static void test_store_demo(void)
{
    fresh();
    model_set_demo(true);
    M.total[DR_COFFEE] = 198; /* demo data */
    brew("Brewing Coffee");
    assert(M.total[DR_COFFEE] == 198); /* demo data is left alone, the real drink is stored */
    model_set_demo(false);
    reboot();
    assert(M.total[DR_COFFEE] == 1);
}

int main(void)
{
    setenv("TZ", "EET-2EEST,M3.5.0/3,M10.5.0/4", 1);
    tzset();
    test_store_count();
    test_store_stop_short();
    test_store_exit();
    test_store_resume();
    test_store_clock_unknown();
    test_store_rollover();
    test_store_crc();
    test_store_maint();
    test_store_demo();
    puts("test_store: OK");
    return 0;
}
