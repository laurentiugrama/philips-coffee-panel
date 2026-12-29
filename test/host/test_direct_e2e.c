/* The ESPHome API client against tools/fake_esphome/server.py over a real TCP socket.
 *
 *   test_direct_e2e PORT [KEY] [--expect-time] the full scenario: brew, power, Stop, select + start;
 *                                              --expect-time: the device must have asked for the time
 *   test_direct_e2e PORT [KEY] --expect ERR    the connect must fail with ERR
 *                                              (needs_key, bad_key, no_encryption)
 * Run by tools/test_host.sh, which starts the fake device. */
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "esphome_api.h"

static int fails;
#define CHECK(c)                                                                  \
    do {                                                                          \
        if (!(c)) {                                                               \
            fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); \
            fails++;                                                              \
        }                                                                         \
    } while (0)

/* ---- transport over a POSIX socket ---- */

static int sock_send(void *ctx, const uint8_t *buf, size_t len)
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

static int sock_recv(void *ctx, uint8_t *buf, size_t cap, int timeout_ms)
{
    int fd = *(int *)ctx;
    struct pollfd p = {.fd = fd, .events = POLLIN};
    int r = poll(&p, 1, timeout_ms);
    if (r == 0) return 0;
    if (r < 0) return errno == EINTR ? 0 : -1;
    ssize_t n = recv(fd, buf, cap, 0);
    return n > 0 ? (int)n : -1;
}

static int64_t mono_ms(void *ctx)
{
    (void)ctx;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int host_rng(void *ctx, unsigned char *out, size_t len)
{
    (void)ctx;
    for (size_t i = 0; i < len; i += 256) /* getentropy: macOS, glibc >= 2.25 */
        if (getentropy(out + i, len - i < 256 ? len - i : 256)) return -1;
    return 0;
}

static int dial(int port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port)};
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, (struct sockaddr *)&a, sizeof a) < 0) {
        perror("connect");
        exit(1);
    }
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    return fd;
}

/* ---- what the panel would keep: object_id -> key, and the latest states ---- */

#define MAXE 40
static struct {
    char object_id[ESPH_ID_MAX];
    uint32_t key;
    esph_kind_t kind;
} ents[MAXE];
static int nents;
static bool entities_done;
static char status[ESPH_STATE_MAX];
static int status_changes;
static int power = -1;
static int time_asked;

static void on_entity(void *u, esph_kind_t kind, const esph_entity_t *e)
{
    (void)u;
    CHECK(!entities_done);
    if (nents < MAXE) {
        snprintf(ents[nents].object_id, sizeof ents[nents].object_id, "%s", e->object_id);
        ents[nents].key = e->key;
        ents[nents].kind = kind;
        nents++;
    }
}

static void on_done(void *u)
{
    (void)u;
    entities_done = true;
}

static uint32_t status_key, power_key;

static void on_text(void *u, uint32_t key, const char *state, bool missing)
{
    (void)u;
    if (key != status_key || missing) return;
    if (strcmp(status, state)) {
        printf("    status: %s\n", state);
        status_changes++;
    }
    snprintf(status, sizeof status, "%s", state);
}

static void on_switch(void *u, uint32_t key, bool state, bool missing)
{
    (void)u;
    if (key == power_key && !missing) power = state;
}

static uint32_t get_time(void *u)
{
    (void)u;
    time_asked++;
    return (uint32_t)time(NULL);
}

static uint32_t key_of(const char *oid, esph_kind_t kind)
{
    for (int i = 0; i < nents; i++)
        if (!strcmp(ents[i].object_id, oid) && ents[i].kind == kind) return ents[i].key;
    fprintf(stderr, "entity %s not found\n", oid);
    fails++;
    return 0;
}

static esph_client_t cli; /* static: like on the device, not on a small stack */

/* Polls until the status reads want, or timeout_ms. */
static bool wait_status(const char *want, int timeout_ms)
{
    int64_t until = mono_ms(NULL) + timeout_ms;
    while (strcmp(status, want)) {
        if (mono_ms(NULL) > until) {
            fprintf(stderr, "timeout waiting for status '%s' (have '%s')\n", want, status);
            fails++;
            return false;
        }
        int r = esph_poll(&cli, 100);
        if (r) {
            fprintf(stderr, "poll: %s\n", esph_err_str(r));
            fails++;
            return false;
        }
    }
    return true;
}

static void idle_for(int ms)
{
    int64_t until = mono_ms(NULL) + ms;
    while (mono_ms(NULL) < until) CHECK(esph_poll(&cli, 50) == ESPH_OK);
}

static int parse_expect(const char *s)
{
    if (!strcmp(s, "needs_key")) return ESPH_ERR_NEEDS_KEY;
    if (!strcmp(s, "bad_key")) return ESPH_ERR_BAD_KEY;
    if (!strcmp(s, "no_encryption")) return ESPH_ERR_NO_ENCRYPTION;
    fprintf(stderr, "unknown --expect %s\n", s);
    exit(2);
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: %s PORT [KEY] [--expect ERR]\n", argv[0]);
        return 2;
    }
    int port = atoi(argv[1]);
    const char *key = NULL;
    int expect = 0;
    bool expect_time = false;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--expect") && i + 1 < argc) expect = parse_expect(argv[++i]);
        else if (!strcmp(argv[i], "--expect-time")) expect_time = true;
        else key = argv[i];
    }
    uint8_t psk[NOISE_KEY_LEN];
    if (key) CHECK(esph_decode_key(key, psk) == 0);
    CHECK(esph_decode_key("not base64!", psk) < 0);
    CHECK(esph_decode_key("c2hvcnQ=", psk) < 0); /* 5 bytes */

    int fd = dial(port);
    esph_transport_t t = {.ctx = &fd, .send = sock_send, .recv = sock_recv, .now_ms = mono_ms, .rng = host_rng};
    esph_callbacks_t cb = {.on_entity = on_entity, .on_entities_done = on_done, .on_text = on_text,
                           .on_switch = on_switch, .get_time = get_time};
    const char *mode = key ? "noise" : "plaintext";
    int r = esph_connect(&cli, &t, key ? psk : NULL, "coffee-panel-test", &cb, ESPH_CONNECT_TIMEOUT_MS);
    if (expect) {
        CHECK(r == expect);
        printf("test_direct_e2e (%s, expect %s): got '%s', %s\n", mode, esph_err_str(expect), esph_err_str(r),
               fails ? "FAIL" : "ok");
        close(fd);
        return fails ? 1 : 0;
    }
    if (r) {
        fprintf(stderr, "connect failed: %s\n", esph_err_str(r));
        return 1;
    }
    CHECK(esph_ready(&cli));
    CHECK(!strcmp(cli.hello.name, "coffee-machine"));
    CHECK(entities_done);
    CHECK(nents == 19);
    status_key = key_of("status", ESPH_KIND_TEXT_SENSOR);
    power_key = key_of("power", ESPH_KIND_SWITCH);
    uint32_t pp = key_of("play_pause", ESPH_KIND_BUTTON);
    uint32_t make_espresso = key_of("make_espresso", ESPH_KIND_BUTTON);
    uint32_t make_coffee = key_of("make_coffee", ESPH_KIND_BUTTON);
    uint32_t select_capp = key_of("select_cappuccino", ESPH_KIND_BUTTON);
    key_of("make_espresso_2x", ESPH_KIND_BUTTON);
    key_of("select_latte_macchiato", ESPH_KIND_BUTTON);

    printf("  [%s] initial state\n", mode);
    if (!wait_status("Idle", 3000)) return 1;
    idle_for(200);
    CHECK(power == 1);

    printf("  [%s] make_espresso -> Brewing Espresso -> Idle\n", mode);
    CHECK(esph_button(&cli, make_espresso) == ESPH_OK);
    wait_status("Brewing Espresso", 2000);
    wait_status("Idle", 5000);

    printf("  [%s] power off -> Cleaning -> Off, power on -> Preparing -> Idle\n", mode);
    CHECK(esph_switch(&cli, power_key, false) == ESPH_OK);
    wait_status("Cleaning", 2000);
    CHECK(power == 0);
    wait_status("Off", 4000);
    CHECK(esph_switch(&cli, power_key, true) == ESPH_OK);
    wait_status("Preparing", 2000);
    CHECK(power == 1);
    wait_status("Idle", 4000);

    printf("  [%s] make_coffee, then play_pause stops it\n", mode);
    CHECK(esph_button(&cli, make_coffee) == ESPH_OK);
    wait_status("Brewing Coffee", 2000);
    int64_t t0 = mono_ms(NULL);
    CHECK(esph_button(&cli, pp) == ESPH_OK);
    wait_status("Idle", 2000);
    CHECK(mono_ms(NULL) - t0 < 1000); /* stopped, not finished */

    printf("  [%s] select_cappuccino, play_pause starts it, play_pause stops it\n", mode);
    CHECK(esph_button(&cli, select_capp) == ESPH_OK);
    wait_status("Cappuccino selected", 2000);
    CHECK(esph_button(&cli, pp) == ESPH_OK);
    wait_status("Brewing Cappuccino", 2000);
    CHECK(esph_button(&cli, pp) == ESPH_OK);
    wait_status("Idle", 2000);

    printf("  [%s] make_hot_water -> Making Hot Water, play_pause stops it\n", mode);
    CHECK(esph_button(&cli, key_of("make_hot_water", ESPH_KIND_BUTTON)) == ESPH_OK);
    wait_status("Making Hot Water", 2000);
    CHECK(esph_button(&cli, pp) == ESPH_OK);
    wait_status("Idle", 2000);

    printf("  [%s] staying connected through device pings\n", mode);
    idle_for(2500);
    CHECK(esph_ready(&cli));

    if (expect_time) CHECK(time_asked > 0);
    esph_end(&cli);
    CHECK(esph_button(&cli, pp) == ESPH_ERR_STATE);
    close(fd);
    printf("test_direct_e2e (%s): %d entities, %d status changes, time asked %d, %s\n", mode, nents,
           status_changes, time_asked, fails ? "FAIL" : "ok");
    return fails ? 1 : 0;
}
