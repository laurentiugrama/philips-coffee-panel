/* ESPHome native API client: talks to the coffee machine's ESPHome device directly,
 * plaintext or Noise-encrypted (api encryption key), without Home Assistant.
 *
 * Portable: it runs over a small transport (send / recv / clock callbacks), so the host
 * tests drive it over a real socket and the device over lwIP. The caller opens and closes
 * the TCP connection (port 6053) and handles reconnecting with backoff.
 *
 * Flow: [Noise handshake] -> Hello (+ empty Authentication) -> ListEntities -> SubscribeStates.
 * Then states arrive through the callbacks, and the client answers pings and time requests.
 *
 * Not thread-safe: call every function from one task. The callbacks run inside esph_poll:
 * they may call esph_button, esph_switch or esph_end, never esph_poll, esph_connect or esph_begin.
 * RAM: everything lives in esph_client_t (1.9 KB on a 64-bit host, a bit less on the device); no allocation. Frames over
 * ESPH_FRAME_MAX are skipped (their content is never needed). */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esphome_pb.h"
#include "noise.h"

#define ESPH_PORT 6053
#define ESPH_FRAME_MAX 1024 /* largest message body kept */
#define ESPH_TX_MAX 160
#define ESPH_CONNECT_TIMEOUT_MS 10000
#define ESPH_KEEPALIVE_MS 20000    /* send a ping after this much silence */
#define ESPH_PING_TIMEOUT_MS 10000 /* ...and give up if nothing comes back */

typedef struct {
    void *ctx;
    /* Sends all len bytes. Returns 0, or <0 on error. */
    int (*send)(void *ctx, const uint8_t *buf, size_t len);
    /* Receives up to cap bytes, waiting up to timeout_ms.
     * Returns the bytes read (>0), 0 on timeout, <0 when closed or on error. */
    int (*recv)(void *ctx, uint8_t *buf, size_t cap, int timeout_ms);
    /* A monotonic clock in milliseconds. */
    int64_t (*now_ms)(void *ctx);
    /* Random bytes for the Noise ephemeral key (needed only with a key). Returns 0 on success. */
    noise_rng_t rng;
    void *rng_ctx;
} esph_transport_t;

typedef enum {
    ESPH_KIND_TEXT_SENSOR,
    ESPH_KIND_SWITCH,
    ESPH_KIND_BUTTON,
    ESPH_KIND_SENSOR,
    ESPH_KIND_BINARY_SENSOR,
} esph_kind_t;

typedef struct {
    void *user;
    /* One call per entity during the connect, then on_entities_done. Any may be NULL. */
    void (*on_entity)(void *user, esph_kind_t kind, const esph_entity_t *e);
    void (*on_entities_done)(void *user);
    void (*on_text)(void *user, uint32_t key, const char *state, bool missing);
    void (*on_switch)(void *user, uint32_t key, bool state, bool missing);
    void (*on_sensor)(void *user, uint32_t key, float state, bool missing);
    /* Unix time for the device's GetTimeRequest, or 0 when the clock is not known. */
    uint32_t (*get_time)(void *user);
} esph_callbacks_t;

enum {
    ESPH_OK = 0,
    ESPH_ERR_IO = -1,          /* send/recv failed or the connection closed */
    ESPH_ERR_TIMEOUT = -2,     /* no answer in time */
    ESPH_ERR_PROTOCOL = -3,    /* malformed data */
    ESPH_ERR_BAD_KEY = -4,     /* the device rejected the encryption key */
    ESPH_ERR_NEEDS_KEY = -5,   /* the device uses encryption; no key given */
    ESPH_ERR_NO_ENCRYPTION = -6, /* a key was given; the device has encryption off */
    ESPH_ERR_PASSWORD = -7,    /* the device wants an API password (not supported) */
    ESPH_ERR_DISCONNECTED = -8, /* the device asked to disconnect */
    ESPH_ERR_STATE = -9,       /* not connected */
    ESPH_ERR_API_VERSION = -10, /* unsupported API major version */
};

typedef enum {
    ESPH_PH_IDLE,
    ESPH_PH_NOISE_HELLO, /* waiting for the server hello */
    ESPH_PH_NOISE_HS,    /* waiting for the handshake answer */
    ESPH_PH_HELLO,       /* waiting for HelloResponse */
    ESPH_PH_LIST,        /* receiving ListEntities */
    ESPH_PH_READY,       /* subscribed; states flowing */
    ESPH_PH_FAILED,
} esph_phase_t;

typedef struct {
    esph_transport_t t;
    esph_callbacks_t cb;
    esph_phase_t phase;
    int error;
    bool encrypted;
    noise_hs_t hs; /* only during the handshake */
    noise_cipher_t tx, rx;
    char client_info[32];
    esph_hello_t hello; /* the device's answer: name, API version */
    int64_t begin_ms, last_rx_ms, ping_sent_ms;
    bool ping_out;
    size_t skip; /* bytes of an oversized frame still to drop */
    size_t rlen;
    uint8_t rbuf[ESPH_FRAME_MAX + 20];
    uint8_t tbuf[ESPH_TX_MAX + 32];
} esph_client_t;

/* Decodes a base64 API encryption key. Returns 0 with 32 bytes in psk, or -1. */
int esph_decode_key(const char *b64, uint8_t psk[NOISE_KEY_LEN]);

/* Starts a session on an open connection: psk NULL for plaintext. Does not block. */
int esph_begin(esph_client_t *c, const esph_transport_t *t, const uint8_t *psk, const char *client_info,
               const esph_callbacks_t *cb);

/* Waits up to timeout_ms for data and handles it: drives the connect phases, delivers
 * states, answers pings, sends keepalive pings. Fails with ESPH_ERR_TIMEOUT when the session
 * is not subscribed ESPH_CONNECT_TIMEOUT_MS after esph_begin. Returns ESPH_OK or an error
 * (the session is then over; close the socket). */
int esph_poll(esph_client_t *c, int timeout_ms);

/* esph_begin, then esph_poll until subscribed (or timeout_ms). */
int esph_connect(esph_client_t *c, const esph_transport_t *t, const uint8_t *psk, const char *client_info,
                 const esph_callbacks_t *cb, int timeout_ms);

/* Commands; ESPH_ERR_STATE unless subscribed. */
int esph_button(esph_client_t *c, uint32_t key);
int esph_switch(esph_client_t *c, uint32_t key, bool on);

/* Sends DisconnectRequest (best effort) and wipes the keys. Close the socket afterwards. */
void esph_end(esph_client_t *c);

bool esph_ready(const esph_client_t *c);
const char *esph_err_str(int err);
