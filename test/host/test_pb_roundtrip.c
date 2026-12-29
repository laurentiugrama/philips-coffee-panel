/* ESPHome protobuf messages: the C encoders must produce the bytes aioesphomeapi's api_pb2
 * produces, and the decoders must read api_pb2's bytes (test/host/esphome_pb_fixtures.txt,
 * made by tools/fake_esphome/gen_pb_fixtures.py). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esphome_pb.h"

static int fails, checks;
#define CHECK(c)                                                                  \
    do {                                                                          \
        checks++;                                                                 \
        if (!(c)) {                                                               \
            fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); \
            fails++;                                                              \
        }                                                                         \
    } while (0)

typedef struct {
    char name[32];
    int id;
    uint8_t data[512];
    size_t len;
    char extra[3][128];
} fx_t;

static fx_t fx[32];
static int nfx;

static int hexval(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

static void load(const char *path)
{
    FILE *fp = fopen(path, "r");
    if (!fp) {
        perror(path);
        exit(1);
    }
    static char line[2048];
    while (fgets(line, sizeof line, fp) && nfx < 32) {
        fx_t *f = &fx[nfx++];
        char *tok[6] = {0};
        int nt = 0;
        for (char *t = strtok(line, " \n"); t && nt < 6; t = strtok(NULL, " \n")) tok[nt++] = t;
        snprintf(f->name, sizeof f->name, "%s", tok[0]);
        f->id = atoi(tok[1]);
        if (tok[2][0] != '-')
            for (const char *s = tok[2]; hexval(s[0]) >= 0; s += 2)
                f->data[f->len++] = (uint8_t)(hexval(s[0]) << 4 | hexval(s[1]));
        for (int i = 0; i < 3 && tok[3 + i]; i++) {
            snprintf(f->extra[i], sizeof f->extra[i], "%s", tok[3 + i]);
            for (char *c = f->extra[i]; *c; c++)
                if (*c == '_' && strncmp(f->name, "list_", 5) == 0 && i == 2) *c = ' ';
                else if (*c == '_' && strncmp(f->name, "text_state", 10) == 0 && i == 0) *c = ' ';
        }
        if (!strcmp(f->extra[0], "-")) f->extra[0][0] = 0;
    }
    fclose(fp);
}

static const fx_t *get(const char *name)
{
    for (int i = 0; i < nfx; i++)
        if (!strcmp(fx[i].name, name)) return &fx[i];
    fprintf(stderr, "missing fixture %s\n", name);
    exit(1);
}

static void check_enc(const char *name, int id, int n, const uint8_t *buf)
{
    const fx_t *f = get(name);
    CHECK(f->id == id);
    CHECK(n == (int)f->len && !memcmp(buf, f->data, f->len));
    if (n != (int)f->len) fprintf(stderr, "  %s: got %d bytes, want %zu\n", name, n, f->len);
}

static void test_encoders(void)
{
    uint8_t b[256];
    check_enc("hello_request", ESPH_HELLO_REQUEST, esph_enc_hello_request(b, sizeof b, "coffee-panel"), b);
    check_enc("button_command", ESPH_BUTTON_COMMAND, esph_enc_button_command(b, sizeof b, 0x9ABCDEF0), b);
    check_enc("switch_command_on", ESPH_SWITCH_COMMAND, esph_enc_switch_command(b, sizeof b, 0x01020304, true), b);
    check_enc("switch_command_off", ESPH_SWITCH_COMMAND, esph_enc_switch_command(b, sizeof b, 0x01020304, false),
              b);
    check_enc("get_time_response", ESPH_GET_TIME_RESPONSE, esph_enc_get_time_response(b, sizeof b, 1767225600), b);
    /* Too small a buffer is an error, not an overflow. */
    CHECK(esph_enc_hello_request(b, 5, "coffee-panel") == -1);
    CHECK(esph_enc_button_command(b, 4, 1) == -1);

    /* And the panel's own decoders of them (used by the tests and to check the fake device). */
    uint32_t key, maj, min;
    bool st;
    char ci[32];
    const fx_t *f = get("hello_request");
    CHECK(esph_dec_hello_request(f->data, f->len, ci, sizeof ci, &maj, &min) == 0);
    CHECK(!strcmp(ci, "coffee-panel") && maj == 1 && min == 10);
    f = get("button_command");
    CHECK(esph_dec_button_command(f->data, f->len, &key) == 0 && key == 0x9ABCDEF0);
    f = get("switch_command_on");
    CHECK(esph_dec_switch_command(f->data, f->len, &key, &st) == 0 && key == 0x01020304 && st);
}

static void test_decoders(void)
{
    const fx_t *f = get("hello_response");
    esph_hello_t h;
    CHECK(f->id == ESPH_HELLO_RESPONSE);
    CHECK(esph_dec_hello_response(f->data, f->len, &h) == 0);
    CHECK(h.api_major == 1 && h.api_minor == 14);
    CHECK(!strcmp(h.server_info, "fake 2026.1.0") && !strcmp(h.name, "coffee-machine"));

    bool bad = false;
    f = get("auth_response_bad");
    CHECK(f->id == ESPH_AUTH_RESPONSE && esph_dec_auth_response(f->data, f->len, &bad) == 0 && bad);

    static const struct {
        const char *name;
        int id;
    } lists[] = {
        {"list_button", ESPH_LIST_BUTTON},      {"list_switch", ESPH_LIST_SWITCH},
        {"list_text_sensor", ESPH_LIST_TEXT_SENSOR}, {"list_sensor", ESPH_LIST_SENSOR},
        {"list_noid_0", ESPH_LIST_BUTTON},      {"list_noid_1", ESPH_LIST_BUTTON},
        {"list_noid_2", ESPH_LIST_BUTTON},
    };
    for (size_t i = 0; i < sizeof lists / sizeof lists[0]; i++) {
        f = get(lists[i].name);
        esph_entity_t e;
        CHECK(f->id == lists[i].id);
        CHECK(esph_dec_list_entity(f->data, f->len, &e) == 0);
        CHECK(!strcmp(e.object_id, f->extra[0]));
        CHECK(e.key == (uint32_t)strtoul(f->extra[1], NULL, 10));
        CHECK(!strcmp(e.name, f->extra[2]));
        if (strcmp(e.object_id, f->extra[0]) || strcmp(e.name, f->extra[2]))
            fprintf(stderr, "  %s: object_id '%s' name '%s'\n", lists[i].name, e.object_id, e.name);
    }

    esph_text_state_t t;
    f = get("text_state");
    CHECK(f->id == ESPH_TEXT_SENSOR_STATE && esph_dec_text_sensor_state(f->data, f->len, &t) == 0);
    CHECK(t.key == 0x80000000 && !strcmp(t.state, "Brewing Espresso") && !t.missing);
    f = get("text_state_missing");
    CHECK(esph_dec_text_sensor_state(f->data, f->len, &t) == 0 && t.key == 5 && t.missing && !t.state[0]);
    /* 80 two-byte characters truncate to whole characters within ESPH_STATE_MAX - 1 bytes. */
    f = get("text_state_long");
    CHECK(esph_dec_text_sensor_state(f->data, f->len, &t) == 0);
    CHECK(strlen(t.state) == 94 && (uint8_t)t.state[93] == 0xa9 && (uint8_t)t.state[92] == 0xc3);

    esph_switch_state_t s;
    f = get("switch_state");
    CHECK(f->id == ESPH_SWITCH_STATE && esph_dec_switch_state(f->data, f->len, &s) == 0);
    CHECK(s.key == 1 && s.state && !s.missing);
    f = get("switch_state_missing");
    CHECK(esph_dec_switch_state(f->data, f->len, &s) == 0 && s.key == 1 && !s.state && s.missing);

    esph_sensor_state_t ss;
    f = get("sensor_state");
    CHECK(f->id == ESPH_SENSOR_STATE && esph_dec_sensor_state(f->data, f->len, &ss) == 0);
    CHECK(ss.key == 42 && ss.state == 12.5f);
}

static void test_malformed(void)
{
    const fx_t *f = get("list_button");
    esph_entity_t e;
    /* Every truncation that cuts a field must be rejected, never read past the end. */
    int rejected = 0;
    for (size_t n = 1; n < f->len; n++) {
        uint8_t *copy = malloc(n); /* exact size, so ASan catches an over-read */
        memcpy(copy, f->data, n);
        if (esph_dec_list_entity(copy, n, &e) < 0) rejected++;
        free(copy);
    }
    CHECK(rejected > 0);
    uint8_t junk[] = {0x0a, 0xff, 0xff, 0xff, 0xff, 0x0f}; /* huge length */
    CHECK(esph_dec_list_entity(junk, sizeof junk, &e) == -1);
    uint8_t zero_field[] = {0x00, 0x01};
    CHECK(esph_dec_list_entity(zero_field, sizeof zero_field, &e) == -1);
    uint8_t group[] = {0x0b}; /* wire type 3 (group) is not supported */
    CHECK(esph_dec_list_entity(group, sizeof group, &e) == -1);
    uint64_t v;
    uint8_t vi[] = {0x80, 0x80};
    CHECK(pb_read_varint(vi, sizeof vi, &v) == 0);
    uint8_t v2[] = {0xac, 0x02};
    CHECK(pb_read_varint(v2, sizeof v2, &v) == 2 && v == 300);
    CHECK(esph_dec_list_entity(NULL, 0, &e) == 0 && e.key == 0 && !e.object_id[0]);

    char oid[8];
    esph_object_id_from_name("Make Espresso", oid, sizeof oid);
    CHECK(!strcmp(oid, "make_es"));
}

int main(int argc, char **argv)
{
    load(argc > 1 ? argv[1] : "test/host/esphome_pb_fixtures.txt");
    test_encoders();
    test_decoders();
    test_malformed();
    printf("test_pb_roundtrip: %d checks, %s\n", checks, fails ? "FAIL" : "ok");
    return fails ? 1 : 0;
}
