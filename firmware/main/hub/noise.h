/* Noise_NNpsk0_25519_ChaChaPoly_SHA256, initiator side only, as the ESPHome
 * native API uses it. Built on mbedTLS (X25519, ChaCha20-Poly1305, SHA-256/HMAC).
 *
 *   -> psk, e
 *   <- e, ee
 *
 * Portable: the same file runs on the device and in the host tests. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NOISE_KEY_LEN 32
#define NOISE_TAG_LEN 16
#define NOISE_MSG1_LEN (NOISE_KEY_LEN + NOISE_TAG_LEN) /* msg1 with an empty payload */

/* Random bytes: returns 0 on success (mbedTLS f_rng signature). */
typedef int (*noise_rng_t)(void *ctx, unsigned char *out, size_t len);

typedef struct {
    uint8_t k[NOISE_KEY_LEN];
    uint64_t n;
    bool has_k;
} noise_cipher_t;

typedef struct {
    uint8_t ck[32], h[32];
    noise_cipher_t cs;
    uint8_t psk[NOISE_KEY_LEN];
    uint8_t e_priv[NOISE_KEY_LEN], e_pub[NOISE_KEY_LEN];
    bool e_set;
    noise_rng_t rng;
    void *rng_ctx;
} noise_hs_t;

/* Starts the handshake. psk is 32 bytes. rng is also used by mbedTLS for blinding. */
int noise_init(noise_hs_t *hs, const uint8_t psk[NOISE_KEY_LEN], const uint8_t *prologue, size_t prologue_len,
               noise_rng_t rng, void *rng_ctx);

/* Tests only: a fixed ephemeral private key instead of a random one. */
int noise_set_ephemeral(noise_hs_t *hs, const uint8_t priv[NOISE_KEY_LEN]);

/* Writes msg1 (e.pub + encrypted payload) into out. *out_len = 32 + plen + 16. */
int noise_write_msg1(noise_hs_t *hs, const uint8_t *payload, size_t plen, uint8_t *out, size_t cap, size_t *out_len);

/* Reads msg2, decrypts its payload into payload (may be NULL if cap is 0 and the payload is empty),
 * and splits into the transport ciphers: tx encrypts initiator->responder, rx decrypts the other way.
 * On success, wipes the handshake state but h. Returns 0, or <0 on a bad message or MAC failure;
 * then the caller must wipe hs (the client does it in fail()). */
int noise_read_msg2(noise_hs_t *hs, const uint8_t *in, size_t in_len, uint8_t *payload, size_t cap,
                    size_t *payload_len, noise_cipher_t *tx, noise_cipher_t *rx);

/* The handshake hash (valid after noise_read_msg2 until noise_init is called again). */
const uint8_t *noise_handshake_hash(const noise_hs_t *hs);

/* Transport messages with an empty AD. In place is allowed (out == in).
 * encrypt writes len + 16 bytes; decrypt takes len >= 16 and writes len - 16 bytes. */
int noise_encrypt(noise_cipher_t *c, const uint8_t *in, size_t len, uint8_t *out);
int noise_decrypt(noise_cipher_t *c, const uint8_t *in, size_t len, uint8_t *out);

/* Wipes key material. */
void noise_cipher_wipe(noise_cipher_t *c);
