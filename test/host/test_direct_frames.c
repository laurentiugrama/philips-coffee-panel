/* The ESPHome API client over an in-memory transport: frames split into single bytes,
 * frames over the 1 KB limit skipped, the requests it sends at each phase, and random
 * garbage (it must fail cleanly, never read out of bounds; ASan watches). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esphome_api.h"

static int fails, checks;
#define CHECK(c)                                                                  \
    do {                                                                          \
        checks++;                                                                 \
        if (!(c)) {                                                               \
            fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); \
            fails++;                                                              \
        }                                                                         \
    } while (0)

/* ---- in-memory transport ---- */

static uint8_t in_buf[16384];
static size_t in_len, in_pos, chunk = 1;
static uint8_t out_buf[4096];
static size_t out_len;
static int64_t clock_ms;
static bool closed;

static int mem_send(void *ctx, const uint8_t *b, size_t n)
{
    (void)ctx;
    if (out_len + n > sizeof out_buf) out_len = 0;
    memcpy(out_buf + out_len, b, n);
    out_len += n;
    return 0;
}

static int mem_recv(void *ctx, uint8_t *b, size_t cap, int timeout_ms)
{
    (void)ctx;
    if (in_pos == in_len) {
        clock_ms += timeout_ms;
        return closed ? -1 : 0;
    }
    size_t n = in_len - in_pos;
    if (n > chunk) n = chunk;
    if (n > cap) n = cap;
    memcpy(b, in_buf + in_pos, n);
    in_pos += n;
    return (int)n;
}

static int64_t mem_now(void *ctx)
{
    (void)ctx;
    return clock_ms;
}

/* Appends a plaintext frame from the device. */
static void dev_msg(int type, const uint8_t *body, size_t len)
{
    pb_out_t o;
    pb_out_init(&o, in_buf + in_len, sizeof in_buf - in_len);
    pb_put_varint_raw(&o, 0); /* the 0x00 preamble */
    pb_put_varint_raw(&o, len);
    pb_put_varint_raw(&o, (uint64_t)type);
    if (o.overflow || o.len + len > sizeof in_buf - in_len) abort();
    if (len) memcpy(o.p + o.len, body, len);
    in_len += o.len + len;
}

static void dev_hello(void)
{
    uint8_t b[64];
    pb_out_t o;
    pb_out_init(&o, b, sizeof b);
    pb_put_uint(&o, 1, 1);
    pb_put_uint(&o, 2, 14);
    pb_put_string(&o, 4, "machine");
    dev_msg(ESPH_HELLO_RESPONSE, b, o.len);
}

static void dev_entity(int type, const char *oid, uint32_t key, const char *name)
{
    uint8_t b[256];
    pb_out_t o;
    pb_out_init(&o, b, sizeof b);
    pb_put_string(&o, 1, oid);
    pb_put_fixed32(&o, 2, key);
    pb_put_string(&o, 3, name);
    dev_msg(type, b, o.len);
}

static void dev_text(uint32_t key, const char *state)
{
    uint8_t b[128];
    pb_out_t o;
    pb_out_init(&o, b, sizeof b);
    pb_put_fixed32(&o, 1, key);
    pb_put_string(&o, 2, state);
    dev_msg(ESPH_TEXT_SENSOR_STATE, b, o.len);
}

/* The message types the client sent since the last call, in order. */
static int sent_types(int *types, int max)
{
    int n = 0;
    size_t p = 0;
    while (p < out_len && n < max) {
        uint64_t len, type;
        if (out_buf[p] != 0) return -1;
        int a = pb_read_varint(out_buf + p + 1, out_len - p - 1, &len);
        int b = pb_read_varint(out_buf + p + 1 + a, out_len - p - 1 - a, &type);
        if (a <= 0 || b <= 0) return -1;
        types[n++] = (int)type;
        p += 1 + a + b + len;
    }
    out_len = 0;
    return n;
}

static int n_entities, n_done;
static char last_text[ESPH_STATE_MAX];
static void on_entity(void *u, esph_kind_t k, const esph_entity_t *e)
{
    (void)u, (void)k, (void)e;
    n_entities++;
}
static void on_done(void *u)
{
    (void)u;
    n_done++;
}
static void on_text(void *u, uint32_t key, const char *s, bool missing)
{
    (void)u, (void)key, (void)missing;
    snprintf(last_text, sizeof last_text, "%s", s);
}

static esph_client_t cli;
static const esph_transport_t T = {.send = mem_send, .recv = mem_recv, .now_ms = mem_now};
static const esph_callbacks_t CB = {.on_entity = on_entity, .on_entities_done = on_done, .on_text = on_text};

static void reset(size_t ch)
{
    in_len = in_pos = out_len = 0;
    chunk = ch;
    closed = false;
    n_entities = n_done = 0;
    last_text[0] = 0;
}

static int pump(int max_polls)
{
    int r = 0;
    for (int i = 0; i < max_polls && !r && in_pos < in_len; i++) r = esph_poll(&cli, 10);
    return r;
}

static void test_byte_by_byte(void)
{
    reset(1);
    CHECK(esph_begin(&cli, &T, NULL, "t", &CB) == ESPH_OK);
    int ty[8];
    CHECK(sent_types(ty, 8) == 2 && ty[0] == ESPH_HELLO_REQUEST && ty[1] == ESPH_AUTH_REQUEST);
    dev_hello();
    CHECK(pump(1000) == ESPH_OK);
    CHECK(cli.phase == ESPH_PH_LIST && !strcmp(cli.hello.name, "machine"));
    CHECK(sent_types(ty, 8) == 1 && ty[0] == ESPH_LIST_ENTITIES_REQUEST);
    dev_entity(ESPH_LIST_TEXT_SENSOR, "status", 1, "Status");
    /* A 3000-byte entity (an unknown type): skipped, the stream stays in step. */
    static uint8_t big[3000];
    memset(big, 'x', sizeof big);
    big[0] = 0x0a, big[1] = 0xd4, big[2] = 0x17; /* field 1, length 2004 ... junk is fine: never parsed */
    dev_msg(52, big, sizeof big);
    dev_entity(ESPH_LIST_BUTTON, "make_espresso", 2, "Make Espresso");
    dev_entity(ESPH_LIST_SWITCH, "", 3, "Power"); /* object_id from the name */
    dev_msg(ESPH_LIST_DONE, NULL, 0);
    CHECK(pump(10000) == ESPH_OK);
    CHECK(n_entities == 3 && n_done == 1 && esph_ready(&cli));
    CHECK(sent_types(ty, 8) == 1 && ty[0] == ESPH_SUBSCRIBE_STATES);

    dev_text(1, "Brewing Espresso");
    dev_msg(ESPH_PING_REQUEST, NULL, 0);
    CHECK(pump(1000) == ESPH_OK);
    CHECK(!strcmp(last_text, "Brewing Espresso"));
    CHECK(sent_types(ty, 8) == 1 && ty[0] == ESPH_PING_RESPONSE);

    /* Silence: a keepalive ping, then a timeout if nothing answers. */
    clock_ms += ESPH_KEEPALIVE_MS + 1;
    CHECK(esph_poll(&cli, 10) == ESPH_OK);
    CHECK(sent_types(ty, 8) == 1 && ty[0] == ESPH_PING_REQUEST);
    clock_ms += ESPH_PING_TIMEOUT_MS + 1;
    CHECK(esph_poll(&cli, 10) == ESPH_ERR_TIMEOUT);
    CHECK(!esph_ready(&cli) && esph_button(&cli, 2) == ESPH_ERR_STATE);
}

static void test_answered_ping_keeps_session(void)
{
    reset(64);
    CHECK(esph_begin(&cli, &T, NULL, "t", &CB) == ESPH_OK);
    dev_hello();
    dev_msg(ESPH_LIST_DONE, NULL, 0);
    CHECK(pump(100) == ESPH_OK && esph_ready(&cli));
    clock_ms += ESPH_KEEPALIVE_MS + 1;
    CHECK(esph_poll(&cli, 10) == ESPH_OK);
    dev_msg(ESPH_PING_RESPONSE, NULL, 0);
    CHECK(pump(10) == ESPH_OK);
    clock_ms += ESPH_PING_TIMEOUT_MS + 1;
    CHECK(esph_poll(&cli, 10) == ESPH_OK); /* sends another ping, no timeout */
    CHECK(esph_ready(&cli));
    /* The device asks to disconnect: answered, session over. */
    out_len = 0;
    dev_msg(ESPH_DISCONNECT_REQUEST, NULL, 0);
    CHECK(pump(10) == ESPH_ERR_DISCONNECTED);
    int ty[4];
    CHECK(sent_types(ty, 4) == 1 && ty[0] == ESPH_DISCONNECT_RESPONSE);
    /* A closed socket is an I/O error. */
    reset(64);
    CHECK(esph_begin(&cli, &T, NULL, "t", &CB) == ESPH_OK);
    closed = true;
    CHECK(esph_poll(&cli, 10) == ESPH_ERR_IO);
    /* A silent device before the subscribe: esph_poll alone times out (no esph_connect). */
    reset(64);
    CHECK(esph_begin(&cli, &T, NULL, "t", &CB) == ESPH_OK);
    CHECK(esph_poll(&cli, 10) == ESPH_OK);
    clock_ms += ESPH_CONNECT_TIMEOUT_MS + 1;
    CHECK(esph_poll(&cli, 10) == ESPH_ERR_TIMEOUT);
}

static void test_auth_and_version(void)
{
    reset(64);
    CHECK(esph_begin(&cli, &T, NULL, "t", &CB) == ESPH_OK);
    dev_hello();
    uint8_t bad[] = {0x08, 0x01};
    dev_msg(ESPH_AUTH_RESPONSE, bad, sizeof bad);
    CHECK(pump(10) == ESPH_ERR_PASSWORD);

    reset(64);
    CHECK(esph_begin(&cli, &T, NULL, "t", &CB) == ESPH_OK);
    uint8_t v2[] = {0x08, 0x02};
    dev_msg(ESPH_HELLO_RESPONSE, v2, sizeof v2);
    CHECK(pump(10) == ESPH_ERR_API_VERSION);
}

static void test_garbage(void)
{
    srand(12345);
    int errors = 0;
    for (int iter = 0; iter < 3000; iter++) {
        reset(1 + (size_t)(rand() % 40));
        if (esph_begin(&cli, &T, NULL, "t", &CB)) continue;
        if (iter % 2) { /* half: garbage after a good start */
            dev_hello();
            dev_msg(ESPH_LIST_DONE, NULL, 0);
        }
        size_t n = 1 + (size_t)(rand() % 600);
        /* Mostly well-formed headers with random bodies, sometimes pure noise. */
        for (size_t i = 0; i < n; i++) in_buf[in_len++] = (uint8_t)rand();
        if (iter % 3 == 0) in_buf[in_len - n] = 0x00;
        int r = pump(2000);
        if (r) errors++;
        CHECK(r <= 0);
    }
    CHECK(errors > 0);
}

int main(void)
{
    test_byte_by_byte();
    test_answered_ping_keeps_session();
    test_auth_and_version();
    test_garbage();
    printf("test_direct_frames: %d checks, %s\n", checks, fails ? "FAIL" : "ok");
    return fails ? 1 : 0;
}
