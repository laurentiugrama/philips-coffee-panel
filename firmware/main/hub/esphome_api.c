/* ESPHome native API client (see esphome_api.h).
 *
 * Framing, per aioesphomeapi's frame helpers:
 *   plaintext: 0x00, varint body length, varint message type, body
 *   Noise:     0x01, u16 BE frame length, frame
 *     handshake: client sends an empty frame (01 00 00), then [0x00 + Noise msg1];
 *                server sends [0x01 (protocol) + name \0 + mac \0], then [0x00 + Noise msg2]
 *                or [0x01 + reason text] ("Handshake MAC failure" for a wrong key);
 *     transport: Encrypt(u16 BE type, u16 BE body length, body). */
#include "esphome_api.h"

#include <stdio.h>
#include <string.h>

#include "mbedtls/base64.h"
#include "mbedtls/platform_util.h"

static const uint8_t PROLOGUE[] = {'N', 'o', 'i', 's', 'e', 'A', 'P', 'I', 'I', 'n', 'i', 't', 0, 0};

const char *esph_err_str(int err)
{
    switch (err) {
    case ESPH_OK: return "ok";
    case ESPH_ERR_IO: return "connection lost";
    case ESPH_ERR_TIMEOUT: return "no answer from the device";
    case ESPH_ERR_PROTOCOL: return "unexpected data from the device";
    case ESPH_ERR_BAD_KEY: return "the device rejected the encryption key";
    case ESPH_ERR_NEEDS_KEY: return "the device uses encryption: enter its API encryption key";
    case ESPH_ERR_NO_ENCRYPTION: return "the device has encryption off: clear the key";
    case ESPH_ERR_PASSWORD: return "the device wants an API password, which is not supported";
    case ESPH_ERR_DISCONNECTED: return "the device closed the session";
    case ESPH_ERR_STATE: return "not connected";
    case ESPH_ERR_API_VERSION: return "unsupported ESPHome API version";
    default: return "error";
    }
}

int esph_decode_key(const char *b64, uint8_t psk[NOISE_KEY_LEN])
{
    char clean[64];
    size_t n = 0;
    if (!b64) return -1;
    for (const char *p = b64; *p; p++) {
        if (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') continue;
        if (n + 1 >= sizeof clean) return -1;
        clean[n++] = *p;
    }
    uint8_t out[48];
    size_t olen = 0;
    int r = mbedtls_base64_decode(out, sizeof out, &olen, (const unsigned char *)clean, n);
    if (!r && olen == NOISE_KEY_LEN) memcpy(psk, out, NOISE_KEY_LEN);
    mbedtls_platform_zeroize(out, sizeof out);
    mbedtls_platform_zeroize(clean, sizeof clean);
    return !r && olen == NOISE_KEY_LEN ? 0 : -1;
}

bool esph_ready(const esph_client_t *c)
{
    return c->phase == ESPH_PH_READY;
}

static int fail(esph_client_t *c, int err)
{
    if (c->phase != ESPH_PH_FAILED) {
        c->phase = ESPH_PH_FAILED;
        c->error = err;
        noise_cipher_wipe(&c->tx);
        noise_cipher_wipe(&c->rx);
        mbedtls_platform_zeroize(&c->hs, sizeof c->hs);
    }
    return c->error;
}

static size_t put_varint(uint8_t *p, uint32_t v)
{
    size_t n = 0;
    do {
        uint8_t b = v & 0x7f;
        v >>= 7;
        p[n++] = b | (v ? 0x80 : 0);
    } while (v);
    return n;
}

/* Frames and sends one message whose body is body[0..len). */
static int send_msg(esph_client_t *c, uint16_t type, const uint8_t *body, size_t len)
{
    if (len > ESPH_TX_MAX) return fail(c, ESPH_ERR_PROTOCOL);
    uint8_t *t = c->tbuf;
    size_t n;
    if (c->encrypted) {
        size_t plain = 4 + len, frame = plain + NOISE_TAG_LEN;
        t[0] = 0x01;
        t[1] = (uint8_t)(frame >> 8);
        t[2] = (uint8_t)frame;
        t[3] = (uint8_t)(type >> 8);
        t[4] = (uint8_t)type;
        t[5] = (uint8_t)(len >> 8);
        t[6] = (uint8_t)len;
        if (len) memcpy(t + 7, body, len);
        if (noise_encrypt(&c->tx, t + 3, plain, t + 3)) return fail(c, ESPH_ERR_PROTOCOL);
        n = 3 + frame;
    } else {
        t[0] = 0x00;
        n = 1;
        n += put_varint(t + n, (uint32_t)len);
        n += put_varint(t + n, type);
        if (len) memcpy(t + n, body, len);
        n += len;
    }
    if (c->t.send(c->t.ctx, t, n) < 0) return fail(c, ESPH_ERR_IO);
    return ESPH_OK;
}

static int send_empty(esph_client_t *c, uint16_t type)
{
    return send_msg(c, type, NULL, 0);
}

static int send_hello(esph_client_t *c)
{
    uint8_t b[64];
    int n = esph_enc_hello_request(b, sizeof b, c->client_info);
    if (n < 0) return fail(c, ESPH_ERR_PROTOCOL);
    int r = send_msg(c, ESPH_HELLO_REQUEST, b, (size_t)n);
    /* An empty AuthenticationRequest (formerly ConnectRequest): old devices need it before
     * anything else; new ones ignore it. Its answer is not awaited, as aioesphomeapi does. */
    if (!r) r = send_empty(c, ESPH_AUTH_REQUEST);
    if (!r) c->phase = ESPH_PH_HELLO; /* on failure, fail() already set FAILED */
    return r;
}

static int kind_of(int type)
{
    switch (type) {
    case ESPH_LIST_TEXT_SENSOR: return ESPH_KIND_TEXT_SENSOR;
    case ESPH_LIST_SWITCH: return ESPH_KIND_SWITCH;
    case ESPH_LIST_BUTTON: return ESPH_KIND_BUTTON;
    case ESPH_LIST_SENSOR: return ESPH_KIND_SENSOR;
    case ESPH_LIST_BINARY_SENSOR: return ESPH_KIND_BINARY_SENSOR;
    default: return -1;
    }
}

/* One decoded message. */
static int dispatch(esph_client_t *c, int type, const uint8_t *b, size_t len)
{
    const esph_callbacks_t *cb = &c->cb;
    switch (type) {
    case ESPH_HELLO_RESPONSE:
        if (c->phase != ESPH_PH_HELLO) return ESPH_OK;
        if (esph_dec_hello_response(b, len, &c->hello)) return fail(c, ESPH_ERR_PROTOCOL);
        if (c->hello.api_major != ESPH_API_MAJOR) return fail(c, ESPH_ERR_API_VERSION);
        c->phase = ESPH_PH_LIST;
        return send_empty(c, ESPH_LIST_ENTITIES_REQUEST);
    case ESPH_AUTH_RESPONSE: {
        bool invalid = false;
        if (esph_dec_auth_response(b, len, &invalid)) return fail(c, ESPH_ERR_PROTOCOL);
        return invalid ? fail(c, ESPH_ERR_PASSWORD) : ESPH_OK;
    }
    case ESPH_LIST_DONE:
        if (c->phase != ESPH_PH_LIST) return ESPH_OK;
        if (cb->on_entities_done) cb->on_entities_done(cb->user);
        c->phase = ESPH_PH_READY;
        return send_empty(c, ESPH_SUBSCRIBE_STATES);
    case ESPH_TEXT_SENSOR_STATE: {
        esph_text_state_t s;
        if (esph_dec_text_sensor_state(b, len, &s)) return fail(c, ESPH_ERR_PROTOCOL);
        if (cb->on_text) cb->on_text(cb->user, s.key, s.state, s.missing);
        return ESPH_OK;
    }
    case ESPH_SWITCH_STATE: {
        esph_switch_state_t s;
        if (esph_dec_switch_state(b, len, &s)) return fail(c, ESPH_ERR_PROTOCOL);
        if (cb->on_switch) cb->on_switch(cb->user, s.key, s.state, s.missing);
        return ESPH_OK;
    }
    case ESPH_SENSOR_STATE: {
        esph_sensor_state_t s;
        if (esph_dec_sensor_state(b, len, &s)) return fail(c, ESPH_ERR_PROTOCOL);
        if (cb->on_sensor) cb->on_sensor(cb->user, s.key, s.state, s.missing);
        return ESPH_OK;
    }
    case ESPH_PING_REQUEST:
        return send_empty(c, ESPH_PING_RESPONSE);
    case ESPH_PING_RESPONSE:
        return ESPH_OK; /* any data clears the outstanding ping */
    case ESPH_GET_TIME_REQUEST: {
        uint32_t now = cb->get_time ? cb->get_time(cb->user) : 0;
        if (!now) return ESPH_OK;
        uint8_t body[8];
        int n = esph_enc_get_time_response(body, sizeof body, now);
        return n < 0 ? fail(c, ESPH_ERR_PROTOCOL) : send_msg(c, ESPH_GET_TIME_RESPONSE, body, (size_t)n);
    }
    case ESPH_DISCONNECT_REQUEST:
        send_empty(c, ESPH_DISCONNECT_RESPONSE);
        return fail(c, ESPH_ERR_DISCONNECTED);
    default: {
        int k = kind_of(type);
        if (k >= 0 && c->phase == ESPH_PH_LIST) {
            esph_entity_t e;
            if (esph_dec_list_entity(b, len, &e)) return fail(c, ESPH_ERR_PROTOCOL);
            if (cb->on_entity) cb->on_entity(cb->user, (esph_kind_t)k, &e);
        }
        return ESPH_OK; /* everything else is not needed */
    }
    }
}

/* One complete Noise frame (p[0..len)). */
static int noise_frame(esph_client_t *c, uint8_t *p, size_t len)
{
    if (c->phase == ESPH_PH_NOISE_HELLO) {
        if (len < 1 || p[0] != 0x01) return fail(c, ESPH_ERR_PROTOCOL);
        /* Optional: the device name, then its MAC, each followed by \0. */
        size_t i = 1, n = 0;
        while (i < len && p[i] && n + 1 < sizeof c->hello.name) c->hello.name[n++] = (char)p[i++];
        c->hello.name[n] = 0;
        c->phase = ESPH_PH_NOISE_HS;
        return ESPH_OK;
    }
    if (c->phase == ESPH_PH_NOISE_HS) {
        if (len < 1) return fail(c, ESPH_ERR_PROTOCOL);
        if (p[0] != 0x00) {
            static const char MAC_FAIL[] = "Handshake MAC failure";
            bool bad_key = len - 1 == sizeof MAC_FAIL - 1 && !memcmp(p + 1, MAC_FAIL, len - 1);
            return fail(c, bad_key ? ESPH_ERR_BAD_KEY : ESPH_ERR_PROTOCOL);
        }
        size_t plen = 0;
        if (noise_read_msg2(&c->hs, p + 1, len - 1, NULL, 0, &plen, &c->tx, &c->rx))
            return fail(c, ESPH_ERR_BAD_KEY); /* MAC failure on the answer: the keys differ */
        mbedtls_platform_zeroize(&c->hs, sizeof c->hs);
        return send_hello(c);
    }
    if (len < NOISE_TAG_LEN + 4) return fail(c, ESPH_ERR_PROTOCOL);
    if (noise_decrypt(&c->rx, p, len, p)) return fail(c, ESPH_ERR_PROTOCOL);
    int type = p[0] << 8 | p[1];
    size_t body = (size_t)p[2] << 8 | p[3];
    if (body > len - NOISE_TAG_LEN - 4) return fail(c, ESPH_ERR_PROTOCOL);
    return dispatch(c, type, p + 4, body);
}

static void drop(esph_client_t *c, size_t n)
{
    memmove(c->rbuf, c->rbuf + n, c->rlen - n);
    c->rlen -= n;
}

/* Handles every complete frame in rbuf. */
static int process(esph_client_t *c)
{
    for (;;) {
        if (c->phase == ESPH_PH_FAILED) return c->error;
        if (c->skip) {
            size_t n = c->skip < c->rlen ? c->skip : c->rlen;
            drop(c, n);
            c->skip -= n;
            if (c->skip) return ESPH_OK;
        }
        if (!c->rlen) return ESPH_OK;
        uint8_t *b = c->rbuf;
        if (c->encrypted) {
            if (b[0] != 0x01) {
                /* A plaintext device answers a Noise hello with a 0x00-framed message. */
                return fail(c, b[0] == 0x00 && c->phase == ESPH_PH_NOISE_HELLO ? ESPH_ERR_NO_ENCRYPTION
                                                                                : ESPH_ERR_PROTOCOL);
            }
            if (c->rlen < 3) return ESPH_OK;
            size_t flen = (size_t)b[1] << 8 | b[2];
            if (3 + flen > sizeof c->rbuf) {
                /* Too big to keep: only possible for messages the panel does not need. Drop it,
                 * keeping the nonce in step; its content is never used. */
                if (c->phase < ESPH_PH_HELLO) return fail(c, ESPH_ERR_PROTOCOL);
                c->rx.n++;
                c->skip = 3 + flen;
                continue;
            }
            if (c->rlen < 3 + flen) return ESPH_OK;
            int r = noise_frame(c, b + 3, flen);
            if (r) return r;
            drop(c, 3 + flen);
        } else {
            if (b[0] != 0x00) {
                /* An encrypted device answers a plaintext hello with a 0x01-framed message. */
                return fail(c, b[0] == 0x01 && c->phase == ESPH_PH_HELLO ? ESPH_ERR_NEEDS_KEY : ESPH_ERR_PROTOCOL);
            }
            uint64_t len, type;
            int n1 = pb_read_varint(b + 1, c->rlen - 1, &len);
            if (n1 < 0) return fail(c, ESPH_ERR_PROTOCOL);
            if (n1 == 0) return ESPH_OK;
            int n2 = pb_read_varint(b + 1 + n1, c->rlen - 1 - (size_t)n1, &type);
            if (n2 == 0) return ESPH_OK;
            if (n2 < 0 || type > 0xffff) return fail(c, ESPH_ERR_PROTOCOL);
            size_t hdr = 1 + (size_t)n1 + (size_t)n2;
            if (len > ESPH_FRAME_MAX) {
                if (len > 0x7fffffff) return fail(c, ESPH_ERR_PROTOCOL);
                c->skip = hdr + (size_t)len;
                continue;
            }
            if (c->rlen < hdr + len) return ESPH_OK;
            int r = dispatch(c, (int)type, b + hdr, (size_t)len);
            if (r) return r;
            drop(c, hdr + (size_t)len);
        }
    }
}

int esph_begin(esph_client_t *c, const esph_transport_t *t, const uint8_t *psk, const char *client_info,
               const esph_callbacks_t *cb)
{
    memset(c, 0, sizeof *c);
    c->t = *t;
    if (cb) c->cb = *cb;
    snprintf(c->client_info, sizeof c->client_info, "%s", client_info ? client_info : "coffee-panel");
    c->last_rx_ms = c->begin_ms = t->now_ms(t->ctx);
    if (!psk) return send_hello(c);
    c->encrypted = true;
    if (noise_init(&c->hs, psk, PROLOGUE, sizeof PROLOGUE, t->rng, t->rng_ctx)) return fail(c, ESPH_ERR_PROTOCOL);
    uint8_t *o = c->tbuf;
    /* Client hello (an empty frame), then the handshake frame [0x00 + msg1]. */
    o[0] = 0x01, o[1] = 0, o[2] = 0;
    size_t mlen = 0;
    if (noise_write_msg1(&c->hs, NULL, 0, o + 7, sizeof c->tbuf - 7, &mlen)) return fail(c, ESPH_ERR_PROTOCOL);
    o[3] = 0x01;
    o[4] = (uint8_t)((mlen + 1) >> 8);
    o[5] = (uint8_t)(mlen + 1);
    o[6] = 0x00;
    c->phase = ESPH_PH_NOISE_HELLO;
    if (c->t.send(c->t.ctx, o, 7 + mlen) < 0) return fail(c, ESPH_ERR_IO);
    return ESPH_OK;
}

int esph_poll(esph_client_t *c, int timeout_ms)
{
    if (c->phase == ESPH_PH_FAILED) return c->error;
    if (c->phase == ESPH_PH_IDLE) return ESPH_ERR_STATE;
    int64_t now = c->t.now_ms(c->t.ctx);
    if (c->phase < ESPH_PH_READY && now - c->begin_ms > ESPH_CONNECT_TIMEOUT_MS) return fail(c, ESPH_ERR_TIMEOUT);
    if (c->phase == ESPH_PH_READY) {
        if (c->ping_out && now - c->ping_sent_ms > ESPH_PING_TIMEOUT_MS) return fail(c, ESPH_ERR_TIMEOUT);
        if (!c->ping_out && now - c->last_rx_ms > ESPH_KEEPALIVE_MS) {
            int r = send_empty(c, ESPH_PING_REQUEST);
            if (r) return r;
            c->ping_out = true;
            c->ping_sent_ms = now;
        }
    }
    size_t room = sizeof c->rbuf - c->rlen;
    if (!room) return fail(c, ESPH_ERR_PROTOCOL); /* cannot happen: big frames are skipped */
    int n = c->t.recv(c->t.ctx, c->rbuf + c->rlen, room, timeout_ms);
    if (n == 0) return ESPH_OK;
    if (n < 0) return fail(c, ESPH_ERR_IO);
    c->rlen += (size_t)n;
    c->last_rx_ms = c->t.now_ms(c->t.ctx);
    c->ping_out = false;
    return process(c);
}

int esph_connect(esph_client_t *c, const esph_transport_t *t, const uint8_t *psk, const char *client_info,
                 const esph_callbacks_t *cb, int timeout_ms)
{
    int r = esph_begin(c, t, psk, client_info, cb);
    int64_t until = t->now_ms(t->ctx) + timeout_ms;
    while (!r && c->phase != ESPH_PH_READY) {
        int64_t left = until - t->now_ms(t->ctx);
        if (left <= 0) return fail(c, ESPH_ERR_TIMEOUT);
        r = esph_poll(c, left < 200 ? (int)left : 200);
    }
    return r;
}

int esph_button(esph_client_t *c, uint32_t key)
{
    if (c->phase != ESPH_PH_READY) return ESPH_ERR_STATE;
    uint8_t b[8];
    int n = esph_enc_button_command(b, sizeof b, key);
    return n < 0 ? ESPH_ERR_PROTOCOL : send_msg(c, ESPH_BUTTON_COMMAND, b, (size_t)n);
}

int esph_switch(esph_client_t *c, uint32_t key, bool on)
{
    if (c->phase != ESPH_PH_READY) return ESPH_ERR_STATE;
    uint8_t b[12];
    int n = esph_enc_switch_command(b, sizeof b, key, on);
    return n < 0 ? ESPH_ERR_PROTOCOL : send_msg(c, ESPH_SWITCH_COMMAND, b, (size_t)n);
}

void esph_end(esph_client_t *c)
{
    if (c->phase >= ESPH_PH_HELLO && c->phase <= ESPH_PH_READY) send_empty(c, ESPH_DISCONNECT_REQUEST);
    fail(c, ESPH_ERR_STATE);
}
