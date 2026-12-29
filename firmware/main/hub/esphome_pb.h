/* The few ESPHome native API messages the panel needs, hand-rolled protobuf.
 * Message ids and field numbers follow aioesphomeapi's api.proto (checked against
 * aioesphomeapi 46.x api_pb2). Unknown fields are skipped, so newer devices still decode. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    ESPH_HELLO_REQUEST = 1,
    ESPH_HELLO_RESPONSE = 2,
    ESPH_AUTH_REQUEST = 3, /* formerly ConnectRequest */
    ESPH_AUTH_RESPONSE = 4, /* formerly ConnectResponse */
    ESPH_DISCONNECT_REQUEST = 5,
    ESPH_DISCONNECT_RESPONSE = 6,
    ESPH_PING_REQUEST = 7,
    ESPH_PING_RESPONSE = 8,
    ESPH_DEVICE_INFO_REQUEST = 9,
    ESPH_DEVICE_INFO_RESPONSE = 10,
    ESPH_LIST_ENTITIES_REQUEST = 11,
    ESPH_LIST_BINARY_SENSOR = 12,
    ESPH_LIST_SENSOR = 16,
    ESPH_LIST_SWITCH = 17,
    ESPH_LIST_TEXT_SENSOR = 18,
    ESPH_LIST_DONE = 19,
    ESPH_SUBSCRIBE_STATES = 20,
    ESPH_BINARY_SENSOR_STATE = 21,
    ESPH_SENSOR_STATE = 25,
    ESPH_SWITCH_STATE = 26,
    ESPH_TEXT_SENSOR_STATE = 27,
    ESPH_SWITCH_COMMAND = 33,
    ESPH_GET_TIME_REQUEST = 36,
    ESPH_GET_TIME_RESPONSE = 37,
    ESPH_LIST_BUTTON = 61,
    ESPH_BUTTON_COMMAND = 62,
};

#define ESPH_API_MAJOR 1
#define ESPH_API_MINOR 10

#define ESPH_ID_MAX 64    /* object_id, name */
#define ESPH_STATE_MAX 96 /* text sensor state */

/* ---- low level ---- */

typedef struct {
    uint8_t *p;
    size_t cap, len;
    bool overflow;
} pb_out_t;

void pb_out_init(pb_out_t *o, uint8_t *buf, size_t cap);
void pb_put_varint_raw(pb_out_t *o, uint64_t v);
void pb_put_uint(pb_out_t *o, uint32_t field, uint64_t v); /* omitted when 0, as proto3 does */
void pb_put_bool(pb_out_t *o, uint32_t field, bool v);
void pb_put_fixed32(pb_out_t *o, uint32_t field, uint32_t v);
void pb_put_string(pb_out_t *o, uint32_t field, const char *s);

typedef struct {
    const uint8_t *p, *end;
} pb_in_t;

typedef struct {
    uint32_t field;
    uint8_t wire; /* 0 varint, 1 fixed64, 2 bytes, 5 fixed32 */
    uint64_t u;   /* varint / fixed value */
    const uint8_t *data; /* wire 2 */
    size_t len;
} pb_field_t;

void pb_in_init(pb_in_t *in, const uint8_t *buf, size_t len);
/* 1: a field was read, 0: end of message, -1: malformed. */
int pb_next(pb_in_t *in, pb_field_t *f);
/* Reads a varint from buf; returns the bytes used, 0 when incomplete, -1 when malformed. */
int pb_read_varint(const uint8_t *buf, size_t len, uint64_t *v);

/* ---- encoders: return the encoded length, or -1 if it does not fit ---- */

int esph_enc_hello_request(uint8_t *buf, size_t cap, const char *client_info);
int esph_enc_button_command(uint8_t *buf, size_t cap, uint32_t key);
int esph_enc_switch_command(uint8_t *buf, size_t cap, uint32_t key, bool state);
int esph_enc_get_time_response(uint8_t *buf, size_t cap, uint32_t epoch);
/* Every other request the panel sends (Auth with no password, ListEntities, SubscribeStates,
 * Ping, PingResponse, Disconnect*) has an empty body. */

/* ---- decoders: return 0, or -1 on a malformed message ---- */

typedef struct {
    uint32_t api_major, api_minor;
    char server_info[ESPH_ID_MAX];
    char name[ESPH_ID_MAX];
} esph_hello_t;

typedef struct {
    uint32_t key;
    char object_id[ESPH_ID_MAX]; /* filled from the name when the device sends none; stays empty if the
                                  * name is empty too (aioesphomeapi then uses the device name; the
                                  * coffee component always names its entities) */
    char name[ESPH_ID_MAX];
} esph_entity_t;

typedef struct {
    uint32_t key;
    char state[ESPH_STATE_MAX];
    bool missing;
} esph_text_state_t;

typedef struct {
    uint32_t key;
    bool state;
    bool missing;
} esph_switch_state_t;

typedef struct {
    uint32_t key;
    float state;
    bool missing;
} esph_sensor_state_t;

int esph_dec_hello_response(const uint8_t *buf, size_t len, esph_hello_t *out);
int esph_dec_auth_response(const uint8_t *buf, size_t len, bool *invalid_password);
/* Any ListEntities*Response: object_id = 1, key = 2, name = 3 in all of them. */
int esph_dec_list_entity(const uint8_t *buf, size_t len, esph_entity_t *out);
int esph_dec_text_sensor_state(const uint8_t *buf, size_t len, esph_text_state_t *out);
int esph_dec_switch_state(const uint8_t *buf, size_t len, esph_switch_state_t *out);
int esph_dec_sensor_state(const uint8_t *buf, size_t len, esph_sensor_state_t *out);
/* For tests and the fake device's side: decoders of what the panel sends. */
int esph_dec_button_command(const uint8_t *buf, size_t len, uint32_t *key);
int esph_dec_switch_command(const uint8_t *buf, size_t len, uint32_t *key, bool *state);
int esph_dec_hello_request(const uint8_t *buf, size_t len, char *client_info, size_t cap, uint32_t *major,
                           uint32_t *minor);

/* aioesphomeapi's compute_object_id: lower-case, space -> '_', anything outside [a-z0-9_-] -> '_'
 * (one '_' per UTF-8 character). */
void esph_object_id_from_name(const char *name, char *out, size_t cap);
