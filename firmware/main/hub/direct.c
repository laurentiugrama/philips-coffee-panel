/* BACKEND_DIRECT: the coffee machine's ESPHome device over the native API, with the local store (direct.h).
   The drink sequence, the busy rule and the alert texts are the same as the Home Assistant backend's (hub_coffee.c). */
#include "direct.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#include "backend.h"
#include "mbedtls/platform_util.h"
#include "coffee.h"
#include "settings.h"
#include "store.h"

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"
#include "mdns.h"
#else
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/random.h>
#include <sys/socket.h>
#endif

#define CLOCK_OK 1577836800
#define HEAT_TIMEOUT_MS 120000  /* Off: power on, wait for Idle */
#define SELECT_TIMEOUT_MS 15000 /* select_*: wait for "<drink> selected" */
#define BREW_TIMEOUT_MS 30000   /* start pressed: wait for Brewing / Making */
#define DIAL_TIMEOUT_MS 5000
#define BACKOFF_MIN_MS 1000
#define BACKOFF_MAX_MS 60000
#define STORE_REFRESH_MS 60000 /* store_on_status with the current status: moves "today" past midnight */
#define MAX_ENT 64
#define QLEN 4

#define LOG(...) printf("direct: " __VA_ARGS__)

/* ---- clock and randomness ---- */

static int64_t mono_ms(void *ctx)
{
    (void)ctx;
#ifdef ESP_PLATFORM
    return esp_timer_get_time() / 1000;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
#endif
}

static int rng(void *ctx, unsigned char *out, size_t len)
{
    (void)ctx;
#ifdef ESP_PLATFORM
    esp_fill_random(out, len);
#else
    for (size_t i = 0; i < len; i += 256)
        if (getentropy(out + i, len - i < 256 ? len - i : 256)) return -1;
#endif
    return 0;
}

/* ---- entities and roles ---- */

typedef struct {
    char oid[ESPH_ID_MAX], name[ESPH_ID_MAX];
    uint32_t key;
    uint8_t kind;
} ent_t;

static ent_t *s_ent; /* MAX_ENT, in PSRAM on the device: only the web dropdown reads it */
static int s_nent;
static struct {
    bool found[ER_COUNT];
    bool select[ER_COUNT]; /* a start role that only selects the drink: Play/Pause starts it */
    uint32_t key[ER_COUNT];
    int16_t ent[ER_COUNT]; /* index in s_ent, -1 if not kept */
} R;

static bool kind_fits(int r, esph_kind_t kind)
{
    return r == ER_STATUS ? kind == ESPH_KIND_TEXT_SENSOR : r == ER_POWER ? kind == ESPH_KIND_SWITCH : kind == ESPH_KIND_BUTTON;
}

static const char *kind_domain(esph_kind_t kind)
{
    return kind == ESPH_KIND_TEXT_SENSOR ? "sensor" : kind == ESPH_KIND_SWITCH ? "switch" : "button";
}

void direct_map_reset(void)
{
    model_lock();
    memset(&R, 0, sizeof R);
    for (int r = 0; r < ER_COUNT; r++) R.ent[r] = -1;
    s_nent = 0;
    model_unlock();
}

void direct_map_entity(esph_kind_t kind, const esph_entity_t *e)
{
    if (kind != ESPH_KIND_TEXT_SENSOR && kind != ESPH_KIND_SWITCH && kind != ESPH_KIND_BUTTON) return;
    model_lock();
    if (!s_ent) {
#ifdef ESP_PLATFORM
        s_ent = heap_caps_calloc(MAX_ENT, sizeof *s_ent, MALLOC_CAP_SPIRAM);
#else
        s_ent = calloc(MAX_ENT, sizeof *s_ent);
#endif
    }
    int idx = -1;
    if (s_ent && s_nent < MAX_ENT) {
        idx = s_nent++;
        ent_t *x = &s_ent[idx];
        snprintf(x->oid, sizeof x->oid, "%s", e->object_id);
        snprintf(x->name, sizeof x->name, "%s", e->name);
        x->key = e->key;
        x->kind = (uint8_t)kind;
    }
    for (int r = 0; r < ER_COUNT; r++) {
        if (R.found[r] || !kind_fits(r, kind)) continue;
        /* a manual mapping wins; otherwise the component's default object id */
        bool hit = S.map[r][0] ? !strcmp(S.map[r], e->object_id) : roles_match_object_id((erole_t)r, e->object_id);
        if (!hit) continue;
        R.found[r] = true;
        R.key[r] = e->key;
        R.ent[r] = (int16_t)idx;
        R.select[r] = r >= ER_START_0 && roles_id_is_select(e->object_id);
    }
    model_unlock();
}

void direct_map_done(void)
{
    model_lock();
    if (!R.found[ER_STATUS]) LOG("the device has no status text sensor (object id %s)\n", S.map[ER_STATUS][0] ? S.map[ER_STATUS] : "status");
    if (!model_demo()) { /* demo mode owns the capabilities until the panel restarts */
        for (int rc = 0; rc < RC_COUNT; rc++) {
            int r = ER_START_0 + rc;
            M.rc_avail[rc] = R.found[r] && (!R.select[r] || R.found[ER_PLAY_PAUSE]);
        }
        M.can_power = R.found[ER_POWER];
        M.can_stop = R.found[ER_PLAY_PAUSE];
        caps_apply_tiles(S.tiles);
        model_dirty();
    }
    model_unlock();
}

uint32_t direct_role_key(erole_t r)
{
    return (int)r >= 0 && r < ER_COUNT && R.found[r] ? R.key[r] : 0;
}

/* ---- session state ---- */

/* 1.8 KB, allocated once when direct mode starts, in PSRAM on the device: only direct mode pays for it. Nothing in
   it needs internal or DMA memory: lwIP copies what it sends and receives, and mbedTLS already runs on PSRAM here
   (CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC). */
static esph_client_t *s_cli;
static int s_fd = -1;
static char s_status[48]; /* the device's last status, also while demo mode hides it from M */
static struct {
    bool active, was_ready, up; /* up: subscribed and the status known */
    bool reconnect;             /* direct_reconnect: the client task drops the session */
    int64_t next_try_ms, store_ms;
    int64_t since_ms, heard_ms; /* model_now_ms of the last connect or loss, of the device's last word; 0 = none */
    int backoff_ms;
    int connects, losses;
    char error[48];
} D = {.backoff_ms = BACKOFF_MIN_MS};

static coffee_cmd_t s_q[QLEN];
static int s_qn;

/* ---- the drink sequence (hub_coffee.c's, with SQ_QUEUED: accepted by send, started by the client task) ---- */
typedef enum { SQ_NONE, SQ_QUEUED, SQ_HEAT, SQ_SELECT, SQ_PRESSED, SQ_BREWING } sq_t;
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

static bool press(erole_t r) { return s_cli && R.found[r] && esph_button(s_cli, R.key[r]) == ESPH_OK; }
static bool switch_set(erole_t r, bool on) { return s_cli && R.found[r] && esph_switch(s_cli, R.key[r], on) == ESPH_OK; }
static bool brewing(void) { return !strncmp(M.status, "Brewing ", 8) || !strcmp(M.status, "Making Hot Water"); }

static bool q_start(recipe_t r)
{
    erole_t role = (erole_t)(ER_START_0 + r);
    if (!press(role)) return false;
    Q.r = r;
    q_set(R.select[role] ? SQ_SELECT : SQ_PRESSED);
    return true;
}

/* model lock held */
static void tick(void)
{
    if (Q.ph == SQ_NONE) return;
    if (model_demo()) { /* demo mode took over: the simulated machine owns script_busy */
        Q.ph = SQ_NONE;
        return;
    }
    status_view_t sv;
    status_view(M.status, M.link_up, &sv);
    int64_t el = model_now_ms() - Q.since_ms;
    bool waiting = Q.ph == SQ_QUEUED || Q.ph == SQ_HEAT || Q.ph == SQ_SELECT; /* nothing started on the machine yet */
    if (!M.link_up) {
        if (waiting) q_fail("The connection was lost before the drink started.");
        else q_set(SQ_NONE);
        return;
    }
    if (waiting && sv.st == MS_PROBLEM) {
        char why[72]; /* status text (39) + the sentence (28) + NUL */
        snprintf(why, sizeof why, "%s: the drink was not started.", sv.text);
        q_fail(why);
        return;
    }
    if (waiting && (!S.controls || settings_controls_locked())) { /* turned off while the drink waited */
        q_fail("The controls were turned off: the drink was not started.");
        return;
    }
    switch (Q.ph) {
    case SQ_QUEUED:
        if (sv.st == MS_OFF && M.can_power) { /* power on, then the drink once the machine is ready */
            if (switch_set(ER_POWER, true)) q_set(SQ_HEAT);
            else q_fail("The drink could not be sent.");
        } else if (sv.st == MS_IDLE) {
            if (!q_start(Q.r)) q_fail("The drink could not be sent.");
        } else {
            q_fail("The drink could not be sent.");
        }
        break;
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
            if (press(ER_PLAY_PAUSE)) q_set(SQ_PRESSED);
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
}

/* The queued commands, in the client task. Model lock held. */
static void run_queue(void)
{
    for (int i = 0; i < s_qn; i++) {
        const coffee_cmd_t *c = &s_q[i];
        status_view_t sv;
        status_view(M.status, M.link_up, &sv);
        switch (c->type) {
        case CMD_POWER:
            /* the confirmed target only: skipped when the machine got there meanwhile */
            if (!M.link_up || !power_target_ok(sv.st, c->arg)) break;
            /* the pending drink is dropped; a press not yet brewing is over too (the machine goes off) */
            if (Q.ph == SQ_QUEUED || Q.ph == SQ_HEAT || Q.ph == SQ_SELECT || Q.ph == SQ_PRESSED) q_set(SQ_NONE);
            if (!switch_set(ER_POWER, c->arg != 0)) model_alert("The machine could not be switched.");
            break;
        case CMD_STOP:
            if (M.link_up && brewing() && !press(ER_PLAY_PAUSE)) model_alert("Stop could not be sent.");
            break;
        case CMD_MAINT_DONE: store_maint_done((mtask_t)c->arg, time(NULL)); break; /* NVS: this task's stack is internal */
        default: break;
        }
    }
    s_qn = 0;
}

/* ---- the device's callbacks (inside esph_poll, client task) ---- */

static void cb_entity(void *u, esph_kind_t kind, const esph_entity_t *e)
{
    (void)u;
    direct_map_entity(kind, e);
}

static void cb_done(void *u)
{
    (void)u;
    direct_map_done();
    LOG("%d entities from %s\n", s_nent, s_cli->hello.name);
}

static void cb_text(void *u, uint32_t key, const char *state, bool missing)
{
    (void)u;
    if (!R.found[ER_STATUS] || key != R.key[ER_STATUS]) return;
    const char *s = missing ? "unknown" : state;
    time_t now = time(NULL);
    model_lock();
    snprintf(s_status, sizeof s_status, "%s", s);
    D.up = true; /* up once the status is known */
    D.store_ms = model_now_ms();
    /* demo mode keeps its own data on screen, but drinks made at the machine meanwhile are still counted */
    store_on_status(s, model_now_ms(), now);
    if (!model_demo()) {
        if (strcmp(M.status, s)) {
            snprintf(M.status, sizeof M.status, "%s", s);
            M.status_changed = now >= CLOCK_OK ? (double)now : 0;
        }
        M.snapshot = true;
        M.link_up = true;
        model_dirty();
        tick();
    }
    model_unlock();
}

static uint32_t cb_time(void *u)
{
    (void)u;
    time_t now = time(NULL);
    return now >= CLOCK_OK ? (uint32_t)now : 0;
}

/* ---- socket transport ---- */

static int t_send(void *ctx, const uint8_t *buf, size_t len)
{
    int fd = *(int *)ctx;
    while (len) {
        ssize_t n = send(fd, buf, len, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return -1;
        buf += n;
        len -= (size_t)n;
    }
    return 0;
}

static int t_recv(void *ctx, uint8_t *buf, size_t cap, int timeout_ms)
{
    int fd = *(int *)ctx;
    fd_set rs;
    FD_ZERO(&rs);
    FD_SET(fd, &rs);
    struct timeval tv = {.tv_sec = timeout_ms / 1000, .tv_usec = (timeout_ms % 1000) * 1000};
    int k = select(fd + 1, &rs, NULL, NULL, &tv);
    if (k == 0) return 0;
    if (k < 0) return errno == EINTR ? 0 : -1;
    ssize_t n = recv(fd, buf, cap, 0);
    return n > 0 ? (int)n : -1;
}

/* "host", "host:port"; a .local name through mDNS on the device */
static int dial(const char *hostport, char *err, size_t errn)
{
    char host[64];
    int port = ESPH_PORT;
    snprintf(host, sizeof host, "%s", hostport);
    char *colon = strrchr(host, ':');
    if (colon) {
        char *end;
        long p = strtol(colon + 1, &end, 10);
        if (!colon[1] || *end || p < 1 || p > 65535) {
            snprintf(err, errn, "bad port in %.32s", hostport);
            return -1;
        }
        port = (int)p;
        *colon = 0;
    }
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port)};
    size_t hl = strlen(host);
    bool resolved = false;
#ifdef ESP_PLATFORM
    if (hl > 6 && !strcasecmp(host + hl - 6, ".local")) {
        host[hl - 6] = 0;
        esp_ip4_addr_t ip = {0};
        if (mdns_query_a(host, 2000, &ip) != ESP_OK) {
            snprintf(err, errn, "%.30s.local not found", host);
            return -1;
        }
        a.sin_addr.s_addr = ip.addr;
        resolved = true;
    }
#else
    (void)hl;
#endif
    if (!resolved) {
        struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM}, *res = NULL;
        if (getaddrinfo(host, NULL, &hints, &res) != 0 || !res) {
            snprintf(err, errn, "%.32s not found", host);
            return -1;
        }
        a.sin_addr = ((struct sockaddr_in *)res->ai_addr)->sin_addr;
        freeaddrinfo(res);
    }
    int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) {
        snprintf(err, errn, "no socket (errno %d)", errno);
        return -1;
    }
    int fl = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    int e = 0;
    if (connect(fd, (struct sockaddr *)&a, sizeof a) != 0) {
        e = errno;
        if (e == EINPROGRESS) {
            fd_set ws;
            FD_ZERO(&ws);
            FD_SET(fd, &ws);
            struct timeval tv = {.tv_sec = DIAL_TIMEOUT_MS / 1000};
            if (select(fd + 1, NULL, &ws, NULL, &tv) <= 0) {
                e = ETIMEDOUT;
            } else {
                socklen_t len = sizeof e;
                getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &len);
            }
        }
    }
    if (e) {
        close(fd);
        snprintf(err, errn, "connect failed (errno %d)", e);
        return -1;
    }
    fcntl(fd, F_SETFL, fl & ~O_NONBLOCK);
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    struct timeval st = {.tv_usec = 500 * 1000}; /* commands are sent with the model lock held: a stuck peer must not
                                                    hold the UI for long */
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &st, sizeof st);
    return fd;
}

/* ---- the session ---- */

static void link_lost(const char *why)
{
    if (s_fd >= 0) {
        esph_end(s_cli);
        close(s_fd);
        s_fd = -1;
    }
    model_lock();
    snprintf(D.error, sizeof D.error, "%s", why);
    if (D.was_ready) {
        D.losses++;
        D.since_ms = model_now_ms();
    }
    if (D.up) {
        snprintf(s_status, sizeof s_status, "unavailable");
        store_on_status("unavailable", model_now_ms(), time(NULL));
    }
    D.active = D.was_ready = D.up = false;
    if (!model_demo()) {
        M.link_up = false;
        model_dirty();
    }
    tick();
    int wait = D.backoff_ms;
    D.next_try_ms = mono_ms(NULL) + wait;
    D.backoff_ms = wait * 2 > BACKOFF_MAX_MS ? BACKOFF_MAX_MS : wait * 2;
    model_unlock();
    LOG("%s; next try in %d s\n", why, wait / 1000);
}

static void try_connect(void)
{
    char err[48] = "";
    if (!S.dev_host[0]) {
        model_lock();
        snprintf(D.error, sizeof D.error, "no device address");
        D.next_try_ms = mono_ms(NULL) + BACKOFF_MAX_MS;
        model_unlock();
        return;
    }
    uint8_t psk[NOISE_KEY_LEN];
    bool key = S.dev_key[0] != 0;
    if (key && esph_decode_key(S.dev_key, psk)) {
        mbedtls_platform_zeroize(psk, sizeof psk);
        model_lock();
        D.backoff_ms = BACKOFF_MAX_MS;
        model_unlock();
        link_lost("the API key is not a valid base64 key");
        return;
    }
    s_fd = dial(S.dev_host, err, sizeof err);
    if (s_fd < 0) {
        mbedtls_platform_zeroize(psk, sizeof psk);
        link_lost(err);
        return;
    }
    direct_map_reset();
    static const esph_callbacks_t cb = {.on_entity = cb_entity, .on_entities_done = cb_done, .on_text = cb_text,
                                        .get_time = cb_time};
    esph_transport_t t = {.ctx = &s_fd, .send = t_send, .recv = t_recv, .now_ms = mono_ms, .rng = rng};
    int r = esph_begin(s_cli, &t, key ? psk : NULL, S.hostname[0] ? S.hostname : "coffee-panel", &cb);
    mbedtls_platform_zeroize(psk, sizeof psk);
    if (r) {
        link_lost(esph_err_str(r));
        return;
    }
    D.active = true;
    LOG("connecting to %s (%s)\n", S.dev_host, key ? "encrypted" : "plaintext");
}

/* About once a minute, the current status again: the store moves "today" past midnight on an idle machine or a
   lost link. Model lock held. */
static void store_refresh(void)
{
    if (model_now_ms() - D.store_ms < STORE_REFRESH_MS) return;
    D.store_ms = model_now_ms();
    store_on_status(D.up ? s_status : "unavailable", D.store_ms, time(NULL));
}

void direct_step(int timeout_ms)
{
    int64_t now = mono_ms(NULL);
    if (!D.active) {
        model_lock();
        run_queue();
        tick();
        store_refresh();
        model_unlock();
        if (now >= D.next_try_ms) {
            try_connect();
        } else {
            int64_t w = D.next_try_ms - now;
#ifdef ESP_PLATFORM
            vTaskDelay(pdMS_TO_TICKS(w < timeout_ms ? w : timeout_ms));
#else
            usleep((useconds_t)(w < timeout_ms ? w : timeout_ms) * 1000);
#endif
        }
        return;
    }
    if (__atomic_exchange_n(&D.reconnect, false, __ATOMIC_ACQ_REL)) {
        link_lost("reconnect asked");
        model_lock();
        D.next_try_ms = 0; /* at once */
        model_unlock();
        return;
    }
    int r = esph_poll(s_cli, timeout_ms);
    if (r) {
        link_lost(esph_err_str(r));
        return;
    }
    model_lock();
    if (esph_ready(s_cli) && !D.was_ready) {
        D.was_ready = true;
        D.connects++;
        D.since_ms = model_now_ms();
        D.backoff_ms = BACKOFF_MIN_MS;
        D.error[0] = 0;
        LOG("connected to %s\n", s_cli->hello.name);
    }
    if (s_cli->last_rx_ms) D.heard_ms = model_now_ms() - (mono_ms(NULL) - s_cli->last_rx_ms);
    run_queue();
    tick();
    store_refresh();
    model_unlock();
}

void direct_reconnect(void) { __atomic_store_n(&D.reconnect, true, __ATOMIC_RELEASE); }

void direct_reset(void)
{
    if (s_fd >= 0) {
        esph_end(s_cli);
        close(s_fd);
        s_fd = -1;
    }
    model_lock();
    D.active = D.was_ready = D.up = false;
    D.next_try_ms = 0;
    D.backoff_ms = BACKOFF_MIN_MS;
    D.error[0] = 0;
    s_qn = 0;
    Q.ph = SQ_NONE;
    M.script_busy = false;
    M.link_up = false;
    model_unlock();
    direct_map_reset();
}

void direct_status(direct_status_t *st)
{
    model_lock();
    memset(st, 0, sizeof *st);
    st->connected = D.was_ready;
    st->since_ms = D.since_ms;
    st->heard_ms = D.heard_ms;
    st->connects = D.connects;
    st->losses = D.losses;
    st->backoff_ms = D.backoff_ms;
    st->entities = s_nent;
    snprintf(st->error, sizeof st->error, "%s", D.error);
    snprintf(st->device, sizeof st->device, "%s", D.was_ready && s_cli ? s_cli->hello.name : "");
    model_unlock();
}

/* ---- the backend ---- */

/* From the UI task: checked here, run by the client task. Drinks go through the sequencer (one at a time); with
   S.controls off nothing is sent. There are no charts to fetch: the local store fills them. */
static bool direct_send(const coffee_cmd_t *c)
{
    if (model_demo()) return false; /* demo mode: nothing reaches the machine */
    if (c->type == CMD_FETCH_CHART) return true;
    if (!S.controls || settings_controls_locked()) {
        printf("direct: controls off, command %d not sent\n", (int)c->type);
        return false;
    }
    model_lock();
    bool ok = false;
    status_view_t sv;
    status_view(M.status, M.link_up, &sv);
    switch (c->type) {
    case CMD_DRINK:
        if (!M.link_up || c->arg < 0 || c->arg >= RC_COUNT || !M.rc_avail[c->arg] || Q.ph != SQ_NONE) break;
        if ((sv.st == MS_OFF && M.can_power) || sv.st == MS_IDLE) {
            Q.r = (recipe_t)c->arg;
            q_set(SQ_QUEUED);
            ok = true;
        }
        break;
    case CMD_POWER: ok = M.link_up && M.can_power && power_target_ok(sv.st, c->arg); break;
    case CMD_STOP: ok = M.link_up && M.can_stop && brewing(); break;
    case CMD_MAINT_DONE: ok = c->arg >= 0 && c->arg < MT_COUNT; break; /* local: works offline too */
    default: break;
    }
    if (ok && c->type != CMD_DRINK) {
        if (s_qn < QLEN) s_q[s_qn++] = *c;
        else ok = false;
    }
    model_unlock();
    return ok;
}

static bool direct_has_history(void) { return false; }

static size_t put_str(char *buf, size_t n, size_t k, const char *s)
{
    if (k < n) buf[k] = '"';
    k++;
    for (; *s; s++) {
        unsigned char ch = (unsigned char)*s;
        char esc[8] = {0};
        if (ch == '"' || ch == '\\') snprintf(esc, sizeof esc, "\\%c", ch);
        else if (ch < 0x20) snprintf(esc, sizeof esc, "\\u%04x", ch);
        else esc[0] = (char)ch;
        for (const char *p = esc; *p; p++, k++)
            if (k < n) buf[k] = *p;
    }
    if (k < n) buf[k] = '"';
    return k + 1;
}

static size_t put_raw(char *buf, size_t n, size_t k, const char *s)
{
    for (; *s; s++, k++)
        if (k < n) buf[k] = *s;
    return k;
}

/* {"entities":[{"id":"make_espresso","name":"Make Espresso","domain":"button"}],
    "roles":[{"key":"status","domain":"sensor","current":"status"}]} */
static size_t direct_discovery_json(char *buf, size_t n)
{
    size_t k = 0;
    model_lock();
    k = put_raw(buf, n, k, "{\"entities\":[");
    for (int i = 0; i < s_nent; i++) {
        k = put_raw(buf, n, k, i ? ",{\"id\":" : "{\"id\":");
        k = put_str(buf, n, k, s_ent[i].oid);
        k = put_raw(buf, n, k, ",\"name\":");
        k = put_str(buf, n, k, s_ent[i].name);
        k = put_raw(buf, n, k, ",\"domain\":");
        k = put_str(buf, n, k, kind_domain((esph_kind_t)s_ent[i].kind));
        k = put_raw(buf, n, k, "}");
    }
    k = put_raw(buf, n, k, "],\"roles\":[");
    for (int r = 0; r < ER_COUNT; r++) {
        k = put_raw(buf, n, k, r ? ",{\"key\":" : "{\"key\":");
        k = put_str(buf, n, k, roles_default_object_id((erole_t)r));
        k = put_raw(buf, n, k, ",\"domain\":");
        k = put_str(buf, n, k, roles_domain((erole_t)r));
        k = put_raw(buf, n, k, ",\"current\":");
        k = put_str(buf, n, k, R.found[r] && R.ent[r] >= 0 ? s_ent[R.ent[r]].oid : "");
        k = put_raw(buf, n, k, "}");
    }
    k = put_raw(buf, n, k, "]}");
    model_unlock();
    if (k >= n) { /* does not fit */
        if (n) buf[0] = 0;
        return 0;
    }
    buf[k] = 0;
    return k;
}

/* The store first, then the backend: until the counts are loaded, the UI's commands still go to the old sender
   (none at boot), so a "maintenance done" cannot be overwritten by the load. */
static void select_backend(void)
{
    store_init();
    model_lock();
    q_set(SQ_NONE);
    s_qn = 0;
    if (!model_demo()) backend_select(&BACKEND_DIRECT); /* demo mode keeps the simulated machine */
    model_unlock();
}

#ifdef ESP_PLATFORM
static void client_task(void *arg)
{
    (void)arg;
    select_backend(); /* NVS: on this task's internal stack */
    for (;;) direct_step(100);
}
#endif

static void direct_start(void)
{
    if (!s_cli) {
#ifdef ESP_PLATFORM
        s_cli = heap_caps_calloc(1, sizeof *s_cli, MALLOC_CAP_SPIRAM);
#else
        s_cli = calloc(1, sizeof *s_cli);
#endif
        if (!s_cli) {
            LOG("no memory for the client\n");
            return;
        }
    }
#ifdef ESP_PLATFORM
    static TaskHandle_t task;
    if (!task) xTaskCreate(client_task, "direct", 8192, NULL, 3, &task);
#else
    select_backend();
#endif
    LOG("device %s, API key %s\n", S.dev_host[0] ? S.dev_host : "(not set)", S.dev_key[0] ? "set" : "not set");
}

const backend_t BACKEND_DIRECT = {.name = "direct",
                                  .start = direct_start,
                                  .send = direct_send,
                                  .has_history = direct_has_history,
                                  .discovery_json = direct_discovery_json};

/* ---- mDNS browse and console ---- */

size_t direct_browse_json(char *buf, size_t n, int timeout_ms)
{
    if (!n) return 0;
    buf[0] = 0;
#ifdef ESP_PLATFORM
    esp_err_t e = mdns_init(); /* already running in station mode: ESP_ERR_INVALID_STATE */
    if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) return 0;
    mdns_result_t *res = NULL;
    if (mdns_query_ptr("_esphomelib", "_tcp", (uint32_t)timeout_ms, 16, &res) != ESP_OK) return 0;
    size_t k = put_raw(buf, n, 0, "[");
    int i = 0;
    for (mdns_result_t *r = res; r; r = r->next) {
        char ip[16] = "", host[80] = "";
        for (mdns_ip_addr_t *a = r->addr; a; a = a->next)
            if (a->addr.type == ESP_IPADDR_TYPE_V4) {
                snprintf(ip, sizeof ip, IPSTR, IP2STR(&a->addr.u_addr.ip4));
                break;
            }
        if (r->hostname) snprintf(host, sizeof host, "%s.local", r->hostname);
        k = put_raw(buf, n, k, i++ ? ",{\"name\":" : "{\"name\":");
        k = put_str(buf, n, k, r->instance_name ? r->instance_name : (r->hostname ? r->hostname : ""));
        k = put_raw(buf, n, k, ",\"host\":");
        k = put_str(buf, n, k, host);
        k = put_raw(buf, n, k, ",\"ip\":");
        k = put_str(buf, n, k, ip);
        char port[24];
        snprintf(port, sizeof port, ",\"port\":%u}", (unsigned)r->port);
        k = put_raw(buf, n, k, port);
    }
    mdns_query_results_free(res);
    k = put_raw(buf, n, k, "]");
    if (k >= n) {
        buf[0] = 0;
        return 0;
    }
    buf[k] = 0;
    return k;
#else
    (void)timeout_ms;
    return 0;
#endif
}

bool direct_console(const char *cmd, const char *a, const char *b)
{
    if (strcmp(cmd, "direct")) return false;
    if (!a) {
        direct_status_t st;
        direct_status(&st);
        const backend_t *cur = backend_current();
        printf("direct: backend %s, mode %d, device %s, API key %s\n", cur ? cur->name : "none", S.mode,
               S.dev_host[0] ? S.dev_host : "(not set)", S.dev_key[0] ? "set" : "not set");
        printf("direct: %s %s, %d entities, connects %d, losses %d, backoff %d s%s%s\n",
               st.connected ? "connected to" : "not connected", st.device, st.entities, st.connects, st.losses,
               st.backoff_ms / 1000, st.error[0] ? ", last error: " : "", st.error);
#ifdef ESP_PLATFORM
        TaskHandle_t t = xTaskGetHandle("direct");
        if (t) printf("direct: task stack never below %u bytes free\n", (unsigned)uxTaskGetStackHighWaterMark(t));
#endif
        return true;
    }
    if (!strcmp(a, "browse")) {
        const size_t n = 2048;
#ifdef ESP_PLATFORM
        char *buf = heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
#else
        char *buf = malloc(n);
#endif
        size_t k = buf ? direct_browse_json(buf, n, 3000) : 0;
        printf("direct: %s\n", !k ? "browse failed, or the list did not fit" : k == 2 ? "nothing found" : buf);
        free(buf);
        return true;
    }
    if (!strcmp(a, "ha")) {
        S.mode = 1;
    } else {
        /* a host name with a dot (name.local, an IP) or host:port, so a typo such as "direct help" saves nothing */
        if ((!strchr(a, '.') && !strchr(a, ':')) || strlen(a) >= sizeof S.dev_host) {
            printf("direct: usage: direct | direct browse | direct ha | direct <host.local|IP>[:port] [key|-]\n");
            return true;
        }
        if (b && strcmp(b, "-")) {
            uint8_t psk[NOISE_KEY_LEN];
            int bad = strlen(b) >= sizeof S.dev_key || esph_decode_key(b, psk);
            mbedtls_platform_zeroize(psk, sizeof psk);
            if (bad) {
                printf("direct: the key must be the device's 32-byte API encryption key in base64; nothing saved\n");
                return true;
            }
        }
        S.mode = 2;
        snprintf(S.dev_host, sizeof S.dev_host, "%s", a);
        if (b) snprintf(S.dev_key, sizeof S.dev_key, "%s", strcmp(b, "-") ? b : ""); /* no key given: keep the saved one */
    }
#ifdef ESP_PLATFORM
    settings_save();
#endif
    printf("direct: mode %d saved (device %s, API key %s), restarting\n", S.mode, S.dev_host, S.dev_key[0] ? "set" : "not set");
#ifdef ESP_PLATFORM
    fflush(stdout);
    vTaskDelay(pdMS_TO_TICKS(200));
    esp_restart();
#endif
    return true;
}
