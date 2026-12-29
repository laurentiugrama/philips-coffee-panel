/* Local store: drink counting (design 7.4, same rule as the Home Assistant blueprint), 30-day and 12-month history and
   maintenance, one NVS blob per record. All state is guarded by the model lock. */
#include "store.h"
#include <string.h>
#ifdef ESP_PLATFORM
#include "esp_log.h"
#include "nvs.h"
#endif

#define CLOCK_OK   1577836800  /* 2020-01-01: earlier means SNTP has not set the clock yet */
#define MIN_BREW_MS 10000
#define RESUME_MS  300000
#define VERSION    1
#define DAYS       30
#define MONTHS     12

/* ---- records: fixed layouts, kept in NVS as they are ---- */
static struct { uint32_t total[DR_COUNT]; int64_t changed[DR_COUNT]; } s_cnt;
/* day / month: the number of the newest (last) row; 0 = no history yet */
static struct { int32_t day; uint16_t v[DAYS][DR_COUNT]; } s_d30;
static struct { int32_t month; uint16_t v[MONTHS][DR_COUNT]; } s_m12;
static struct { int64_t ts[MT_COUNT]; uint32_t cups[MT_COUNT]; uint8_t logged[MT_COUNT]; } s_mnt;

/* ---- counting state, RAM only ---- */
static const struct { const char *status; uint8_t drink, cups; } BREWING[] = {
    {"Brewing Espresso", DR_ESPRESSO, 1}, {"Brewing 2x Espresso", DR_ESPRESSO, 2},
    {"Brewing Coffee", DR_COFFEE, 1}, {"Brewing 2x Coffee", DR_COFFEE, 2},
    {"Brewing Americano", DR_AMERICANO, 1}, {"Brewing 2x Americano", DR_AMERICANO, 2},
    {"Brewing Cappuccino", DR_CAPPUCCINO, 1}, {"Brewing Latte Macchiato", DR_LATTE, 1},
    {"Making Hot Water", DR_HOT_WATER, 1},
};
static char s_status[48];
static int s_brewing = -1;     /* index in BREWING of the current status, -1 = not brewing */
static int64_t s_since_ms;     /* when the current status began */
static int s_counted = -1;     /* resume guard: the brewing status counted last, until Idle or Off */
static int64_t s_counted_ms;
static int32_t s_shown_day;    /* the day M was last filled for, 0 = not yet */

/* ---- NVS (the host tests provide these three) ---- */
#ifdef ESP_PLATFORM
static nvs_handle_t s_nvs;
static bool s_nvs_open;

static bool nvs_ready(void)
{
    if (!s_nvs_open) s_nvs_open = nvs_open("store", NVS_READWRITE, &s_nvs) == ESP_OK;
    return s_nvs_open;
}
static bool store_nvs_get(const char *key, void *buf, size_t *n)
{
    return nvs_ready() && nvs_get_blob(s_nvs, key, buf, n) == ESP_OK;
}
static void store_nvs_set(const char *key, const void *buf, size_t n)
{
    esp_err_t err = nvs_ready() ? nvs_set_blob(s_nvs, key, buf, n) : ESP_FAIL;
    if (err != ESP_OK) ESP_LOGE("store", "writing %s failed: %s", key, esp_err_to_name(err));
}
static void store_nvs_commit(void)
{
    if (nvs_ready() && nvs_commit(s_nvs) != ESP_OK) ESP_LOGE("store", "commit failed");
}
void store_erase(void)
{
    model_lock(); /* no count is written half-way through */
    memset(&s_cnt, 0, sizeof s_cnt);
    memset(&s_d30, 0, sizeof s_d30);
    memset(&s_m12, 0, sizeof s_m12);
    memset(&s_mnt, 0, sizeof s_mnt);
    if (nvs_ready() && (nvs_erase_all(s_nvs) != ESP_OK || nvs_commit(s_nvs) != ESP_OK)) ESP_LOGE("store", "erase failed");
    model_unlock();
}
#else
bool store_nvs_get(const char *key, void *buf, size_t *n);
void store_nvs_set(const char *key, const void *buf, size_t n);
void store_nvs_commit(void);
#endif

/* ---- blobs: {u16 version, u16 len, payload, u32 crc32 of all before it} ---- */
#define BLOB_EXTRA 8
#define BLOB_MAX   (sizeof s_d30 + BLOB_EXTRA)
_Static_assert(sizeof s_cnt <= sizeof s_d30 && sizeof s_m12 <= sizeof s_d30 && sizeof s_mnt <= sizeof s_d30,
               "BLOB_MAX holds every record");

static uint32_t crc32(const uint8_t *p, size_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    while (n--) {
        c ^= *p++;
        for (int i = 0; i < 8; i++) c = (c >> 1) ^ (0xEDB88320u & -(c & 1));
    }
    return ~c;
}

static void save(const char *key, const void *rec, uint16_t len)
{
    uint8_t b[BLOB_MAX];
    uint16_t head[2] = {VERSION, len};
    memcpy(b, head, 4);
    memcpy(b + 4, rec, len);
    uint32_t crc = crc32(b, 4 + len);
    memcpy(b + 4 + len, &crc, 4);
    store_nvs_set(key, b, len + BLOB_EXTRA);
}

/* A missing or damaged blob leaves the record empty. */
static void load(const char *key, void *rec, uint16_t len)
{
    uint8_t b[BLOB_MAX];
    size_t n = sizeof b;
    uint16_t head[2];
    uint32_t crc;
    memset(rec, 0, len);
    if (!store_nvs_get(key, b, &n) || n != (size_t)len + BLOB_EXTRA) return;
    memcpy(head, b, 4);
    memcpy(&crc, b + 4 + len, 4);
    if (head[0] != VERSION || head[1] != len || crc != crc32(b, 4 + len)) return;
    memcpy(rec, b + 4, len);
}

/* ---- calendar ---- */
/* days since 1970-01-01 of a calendar date: whole local days, whatever their length in seconds */
static int32_t day_number(int y, int m, int d)
{
    y -= m <= 2;
    int era = y / 400, yoe = y - era * 400;
    int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    return era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}

/* Moves the newest row of a history to `key`, dropping the rows that age out. A clock that went back only renames
   the newest row. */
static void shift(uint16_t (*v)[DR_COUNT], int n, int32_t *last, int32_t key)
{
    if (*last && key > *last) {
        int k = key - *last < n ? (int)(key - *last) : n;
        memmove(v, v + k, (size_t)(n - k) * sizeof *v);
        memset(v + n - k, 0, (size_t)k * sizeof *v);
    }
    *last = key;
}

/* Brings both histories to today. RAM only: the stored keys make the same shift after a reboot. */
static void roll(time_t now)
{
    struct tm t;
    localtime_r(&now, &t);
    shift(s_d30.v, DAYS, &s_d30.day, day_number(t.tm_year + 1900, t.tm_mon + 1, t.tm_mday));
    shift(s_m12.v, MONTHS, &s_m12.month, (t.tm_year + 1900) * 12 + t.tm_mon);
}

/* ---- model ---- */
static uint32_t cups_total(void)
{
    uint32_t n = 0;
    for (int d = 0; d < DR_COUNT; d++) n += s_cnt.total[d];
    return n;
}

static void publish_totals(void)
{
    for (int d = 0; d < DR_COUNT; d++) {
        M.total[d] = (int)s_cnt.total[d];
        M.total_changed[d] = (double)s_cnt.changed[d];
    }
    M.cups_total = cups_total();
}

static void publish_maint(void)
{
    for (int i = 0; i < MT_COUNT; i++)
        M.maint[i] = (mtask_in_t){s_mnt.logged[i] != 0, (double)s_mnt.ts[i], (double)s_mnt.cups[i]};
}

static void publish_chart(period_t p, time_t now)
{
    chart_t *c = &M.chart[p];
    bool month = p == PER_12M;
    int n = p == PER_7D ? 7 : month ? MONTHS : DAYS;
    memset(c, 0, sizeof *c);
    c->n = n;
    c->valid = true;
    for (int i = 0; i < n; i++) {
        const uint16_t *row = month ? s_m12.v[i] : s_d30.v[DAYS - n + i];
        for (int d = 0; d < DR_COUNT; d++) c->v[i][d] = (int16_t)(row[d] < INT16_MAX ? row[d] : INT16_MAX);
        struct tm t;
        localtime_r(&now, &t);
        t.tm_hour = 12; t.tm_min = 0; t.tm_sec = 0; t.tm_isdst = -1;
        if (month) { t.tm_mday = 1; t.tm_mon -= n - 1 - i; }
        else t.tm_mday -= n - 1 - i;
        mktime(&t); /* normalizes the date */
        c->label[i] = (int8_t)(month ? t.tm_mon + 1 : t.tm_mday);
    }
    M.chart_ms[p] = model_now_ms();
}

/* Everything, after roll(now). */
static void publish(time_t now)
{
    publish_totals();
    publish_maint();
    for (int d = 0; d < DR_COUNT; d++) {
        M.today[d] = s_d30.v[DAYS - 1][d];
        M.month[d] = s_m12.v[MONTHS - 1][d];
    }
    for (int p = 0; p < PER_COUNT; p++) publish_chart((period_t)p, now);
    s_shown_day = s_d30.day;
    model_dirty();
}

static void add(uint16_t *v, int cups) { *v = (uint16_t)(*v + cups < UINT16_MAX ? *v + cups : UINT16_MAX); }

static void count(int b, time_t now)
{
    int d = BREWING[b].drink, cups = BREWING[b].cups;
    s_cnt.total[d] += (uint32_t)cups;
    s_cnt.changed[d] = (int64_t)now;
    add(&s_d30.v[DAYS - 1][d], cups);
    add(&s_m12.v[MONTHS - 1][d], cups);
    save("cnt", &s_cnt, sizeof s_cnt);
    save("d30", &s_d30, sizeof s_d30);
    save("m12", &s_m12, sizeof s_m12);
    store_nvs_commit();
}

/* ---- API ---- */
void store_init(void)
{
    model_lock();
    load("cnt", &s_cnt, sizeof s_cnt);
    load("d30", &s_d30, sizeof s_d30);
    load("m12", &s_m12, sizeof s_m12);
    load("mnt", &s_mnt, sizeof s_mnt);
    s_status[0] = 0;
    s_brewing = s_counted = -1;
    s_shown_day = 0;
    if (!model_demo()) { /* today, month and the charts follow once the clock is known */
        publish_totals();
        publish_maint();
        model_dirty();
    }
    model_unlock();
}

void store_on_status(const char *status, int64_t now_ms, time_t now)
{
    const char *s = status ? status : "";
    bool clock_ok = now >= CLOCK_OK, counted = false;
    model_lock();
    if (clock_ok) roll(now);
    if (strncmp(s, s_status, sizeof s_status - 1)) {
        int next = -1;
        for (size_t i = 0; i < sizeof BREWING / sizeof BREWING[0]; i++)
            if (!strcmp(s, BREWING[i].status)) next = (int)i;
        /* a drink is over when its brewing status gives way to a known status that is not brewing */
        bool over = s_brewing >= 0 && next < 0 && *s && strcmp(s, "unavailable") && strcmp(s, "unknown");
        if (over && clock_ok && now_ms - s_since_ms >= MIN_BREW_MS &&
            (s_counted != s_brewing || now_ms - s_counted_ms >= RESUME_MS)) {
            count(s_brewing, now);
            s_counted = s_brewing;
            s_counted_ms = now_ms;
            counted = true;
        }
        if (!strcmp(s, "Idle") || !strcmp(s, "Off")) s_counted = -1;
        s_brewing = next;
        s_since_ms = now_ms;
        strncpy(s_status, s, sizeof s_status - 1);
    }
    /* demo mode keeps its own data on screen; real drinks are still stored */
    if (clock_ok && !model_demo() && (counted || s_shown_day != s_d30.day)) publish(now);
    model_unlock();
}

void store_maint_done(mtask_t t, time_t now)
{
    if ((int)t < 0 || t >= MT_COUNT) return;
    model_lock();
    if (now < CLOCK_OK) {
        model_alert("The clock is not set yet. Try again in a minute.");
    } else {
        s_mnt.logged[t] = 1;
        s_mnt.ts[t] = (int64_t)now;
        s_mnt.cups[t] = cups_total();
        save("mnt", &s_mnt, sizeof s_mnt);
        store_nvs_commit();
        if (!model_demo()) {
            publish_maint();
            model_dirty();
        }
    }
    model_unlock();
}
