/* Noise_NNpsk0_25519_ChaChaPoly_SHA256 initiator (see noise.h).
 * Follows the Noise spec rev 34: SymmetricState with HKDF over HMAC-SHA256,
 * the psk modifier (MixKey on every "e" token), nonce = 32 zero bits + 64-bit little-endian n. */
#include "noise.h"

#include <string.h>

#include "mbedtls/chachapoly.h"
#include "mbedtls/ecp.h"
#include "mbedtls/md.h"
#include "mbedtls/platform_util.h"

#define HASHLEN 32
static const char PROTOCOL_NAME[] = "Noise_NNpsk0_25519_ChaChaPoly_SHA256";

/* ---- hash, HMAC, HKDF ---- */

static int sha256(const uint8_t *a, size_t alen, const uint8_t *b, size_t blen, uint8_t out[HASHLEN])
{
    mbedtls_md_context_t md;
    mbedtls_md_init(&md);
    int r = mbedtls_md_setup(&md, mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), 0);
    if (!r) r = mbedtls_md_starts(&md);
    if (!r && alen) r = mbedtls_md_update(&md, a, alen);
    if (!r && blen) r = mbedtls_md_update(&md, b, blen);
    if (!r) r = mbedtls_md_finish(&md, out);
    mbedtls_md_free(&md);
    return r ? -1 : 0;
}

static int hmac(const uint8_t key[HASHLEN], const uint8_t *a, size_t alen, const uint8_t *b, size_t blen,
                uint8_t out[HASHLEN])
{
    mbedtls_md_context_t md;
    mbedtls_md_init(&md);
    int r = mbedtls_md_setup(&md, mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), 1);
    if (!r) r = mbedtls_md_hmac_starts(&md, key, HASHLEN);
    if (!r && alen) r = mbedtls_md_hmac_update(&md, a, alen);
    if (!r && blen) r = mbedtls_md_hmac_update(&md, b, blen);
    if (!r) r = mbedtls_md_hmac_finish(&md, out);
    mbedtls_md_free(&md);
    return r ? -1 : 0;
}

/* HKDF(ck, ikm) -> o1, o2 [, o3]; o3 may be NULL. */
static int hkdf(const uint8_t ck[HASHLEN], const uint8_t *ikm, size_t ikm_len, uint8_t o1[HASHLEN],
                uint8_t o2[HASHLEN], uint8_t *o3)
{
    uint8_t tk[HASHLEN], t[HASHLEN + 1];
    int r = hmac(ck, ikm, ikm_len, NULL, 0, tk);
    const uint8_t one = 1;
    if (!r) r = hmac(tk, &one, 1, NULL, 0, t);
    if (!r) {
        memcpy(o1, t, HASHLEN);
        t[HASHLEN] = 2;
        r = hmac(tk, t, HASHLEN + 1, NULL, 0, o2);
    }
    if (!r && o3) {
        memcpy(t, o2, HASHLEN);
        t[HASHLEN] = 3;
        r = hmac(tk, t, HASHLEN + 1, NULL, 0, o3);
    }
    mbedtls_platform_zeroize(tk, sizeof tk);
    mbedtls_platform_zeroize(t, sizeof t);
    return r;
}

/* ---- CipherState ---- */

static void nonce_bytes(uint64_t n, uint8_t out[12])
{
    memset(out, 0, 4);
    for (int i = 0; i < 8; i++) out[4 + i] = (uint8_t)(n >> (8 * i));
}

static int cipher_encrypt_ad(noise_cipher_t *c, const uint8_t *ad, size_t adlen, const uint8_t *in, size_t len,
                             uint8_t *out)
{
    if (!c->has_k) {
        if (out != in) memmove(out, in, len);
        return 0;
    }
    if (c->n == UINT64_MAX) return -1;
    uint8_t nonce[12];
    nonce_bytes(c->n, nonce);
    mbedtls_chachapoly_context ctx;
    mbedtls_chachapoly_init(&ctx);
    int r = mbedtls_chachapoly_setkey(&ctx, c->k);
    if (!r) r = mbedtls_chachapoly_encrypt_and_tag(&ctx, len, nonce, ad, adlen, in, out, out + len);
    mbedtls_chachapoly_free(&ctx);
    if (r) return -1;
    c->n++;
    return 0;
}

static int cipher_decrypt_ad(noise_cipher_t *c, const uint8_t *ad, size_t adlen, const uint8_t *in, size_t len,
                             uint8_t *out)
{
    if (!c->has_k) {
        if (out != in) memmove(out, in, len);
        return 0;
    }
    if (len < NOISE_TAG_LEN || c->n == UINT64_MAX) return -1;
    uint8_t nonce[12];
    nonce_bytes(c->n, nonce);
    mbedtls_chachapoly_context ctx;
    mbedtls_chachapoly_init(&ctx);
    int r = mbedtls_chachapoly_setkey(&ctx, c->k);
    if (!r)
        r = mbedtls_chachapoly_auth_decrypt(&ctx, len - NOISE_TAG_LEN, nonce, ad, adlen, in + len - NOISE_TAG_LEN, in,
                                            out);
    mbedtls_chachapoly_free(&ctx);
    if (r) return -1;
    c->n++;
    return 0;
}

int noise_encrypt(noise_cipher_t *c, const uint8_t *in, size_t len, uint8_t *out)
{
    if (!c->has_k) return -1; /* transport needs a key */
    return cipher_encrypt_ad(c, NULL, 0, in, len, out);
}

int noise_decrypt(noise_cipher_t *c, const uint8_t *in, size_t len, uint8_t *out)
{
    if (!c->has_k) return -1;
    return cipher_decrypt_ad(c, NULL, 0, in, len, out);
}

void noise_cipher_wipe(noise_cipher_t *c)
{
    mbedtls_platform_zeroize(c, sizeof *c);
}

/* ---- SymmetricState ---- */

static int mix_hash(noise_hs_t *hs, const uint8_t *data, size_t len)
{
    return sha256(hs->h, HASHLEN, data, len, hs->h);
}

static int mix_key(noise_hs_t *hs, const uint8_t *ikm, size_t len)
{
    uint8_t k[HASHLEN];
    int r = hkdf(hs->ck, ikm, len, hs->ck, k, NULL);
    if (!r) {
        memcpy(hs->cs.k, k, NOISE_KEY_LEN);
        hs->cs.n = 0;
        hs->cs.has_k = true;
    }
    mbedtls_platform_zeroize(k, sizeof k);
    return r;
}

static int mix_key_and_hash(noise_hs_t *hs, const uint8_t *ikm, size_t len)
{
    uint8_t th[HASHLEN], k[HASHLEN];
    int r = hkdf(hs->ck, ikm, len, hs->ck, th, k);
    if (!r) r = mix_hash(hs, th, HASHLEN);
    if (!r) {
        memcpy(hs->cs.k, k, NOISE_KEY_LEN);
        hs->cs.n = 0;
        hs->cs.has_k = true;
    }
    mbedtls_platform_zeroize(k, sizeof k);
    return r;
}

static int encrypt_and_hash(noise_hs_t *hs, const uint8_t *in, size_t len, uint8_t *out, size_t *out_len)
{
    if (cipher_encrypt_ad(&hs->cs, hs->h, HASHLEN, in, len, out)) return -1;
    *out_len = len + (hs->cs.has_k ? NOISE_TAG_LEN : 0);
    return mix_hash(hs, out, *out_len);
}

/* ---- X25519 via mbedtls_ecp ---- */

static void clamp(uint8_t k[32])
{
    k[0] &= 248;
    k[31] &= 127;
    k[31] |= 64;
}

/* out = X25519(priv, point); point NULL means the base point. */
static int x25519(const uint8_t priv[32], const uint8_t *point, uint8_t out[32], noise_rng_t rng, void *rng_ctx)
{
    mbedtls_ecp_group grp;
    mbedtls_ecp_point P, R;
    mbedtls_mpi d;
    mbedtls_ecp_group_init(&grp);
    mbedtls_ecp_point_init(&P);
    mbedtls_ecp_point_init(&R);
    mbedtls_mpi_init(&d);
    uint8_t k[32];
    memcpy(k, priv, 32);
    clamp(k);
    size_t olen = 0;
    int r = mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_CURVE25519);
    if (!r) r = mbedtls_mpi_read_binary_le(&d, k, 32);
    if (!r) {
        if (point) r = mbedtls_ecp_point_read_binary(&grp, &P, point, 32);
        else r = mbedtls_ecp_copy(&P, &grp.G);
    }
    if (!r) r = mbedtls_ecp_mul(&grp, &R, &d, &P, rng, rng_ctx);
    if (!r) r = mbedtls_ecp_point_write_binary(&grp, &R, MBEDTLS_ECP_PF_UNCOMPRESSED, &olen, out, 32);
    if (!r && olen != 32) r = -1;
    /* An all-zero shared secret means a low-order point: reject it. */
    if (!r && point) {
        uint8_t acc = 0;
        for (int i = 0; i < 32; i++) acc |= out[i];
        if (!acc) r = -1;
    }
    mbedtls_platform_zeroize(k, sizeof k);
    mbedtls_mpi_free(&d);
    mbedtls_ecp_point_free(&R);
    mbedtls_ecp_point_free(&P);
    mbedtls_ecp_group_free(&grp);
    return r ? -1 : 0;
}

/* ---- HandshakeState ---- */

int noise_init(noise_hs_t *hs, const uint8_t psk[NOISE_KEY_LEN], const uint8_t *prologue, size_t prologue_len,
               noise_rng_t rng, void *rng_ctx)
{
    memset(hs, 0, sizeof *hs);
    hs->rng = rng;
    hs->rng_ctx = rng_ctx;
    memcpy(hs->psk, psk, NOISE_KEY_LEN);
    /* The name is longer than HASHLEN, so h = HASH(name). */
    if (sha256((const uint8_t *)PROTOCOL_NAME, sizeof PROTOCOL_NAME - 1, NULL, 0, hs->h)) return -1;
    memcpy(hs->ck, hs->h, HASHLEN);
    return mix_hash(hs, prologue, prologue_len);
}

int noise_set_ephemeral(noise_hs_t *hs, const uint8_t priv[NOISE_KEY_LEN])
{
    memcpy(hs->e_priv, priv, NOISE_KEY_LEN);
    if (x25519(hs->e_priv, NULL, hs->e_pub, hs->rng, hs->rng_ctx)) return -1;
    hs->e_set = true;
    return 0;
}

int noise_write_msg1(noise_hs_t *hs, const uint8_t *payload, size_t plen, uint8_t *out, size_t cap, size_t *out_len)
{
    if (cap < NOISE_KEY_LEN + plen + NOISE_TAG_LEN) return -1;
    if (!hs->e_set) {
        uint8_t k[NOISE_KEY_LEN];
        if (!hs->rng || hs->rng(hs->rng_ctx, k, sizeof k)) return -1;
        int r = noise_set_ephemeral(hs, k);
        mbedtls_platform_zeroize(k, sizeof k);
        if (r) return -1;
    }
    /* psk */
    if (mix_key_and_hash(hs, hs->psk, NOISE_KEY_LEN)) return -1;
    /* e (with the psk modifier, also MixKey) */
    memcpy(out, hs->e_pub, NOISE_KEY_LEN);
    if (mix_hash(hs, hs->e_pub, NOISE_KEY_LEN) || mix_key(hs, hs->e_pub, NOISE_KEY_LEN)) return -1;
    size_t n = 0;
    if (encrypt_and_hash(hs, payload, plen, out + NOISE_KEY_LEN, &n)) return -1;
    *out_len = NOISE_KEY_LEN + n;
    return 0;
}

int noise_read_msg2(noise_hs_t *hs, const uint8_t *in, size_t in_len, uint8_t *payload, size_t cap,
                    size_t *payload_len, noise_cipher_t *tx, noise_cipher_t *rx)
{
    if (!hs->e_set || in_len < NOISE_KEY_LEN + NOISE_TAG_LEN) return -1;
    const uint8_t *re = in;
    if (mix_hash(hs, re, NOISE_KEY_LEN) || mix_key(hs, re, NOISE_KEY_LEN)) return -1;
    uint8_t dh[32];
    int r = x25519(hs->e_priv, re, dh, hs->rng, hs->rng_ctx);
    if (!r) r = mix_key(hs, dh, sizeof dh);
    mbedtls_platform_zeroize(dh, sizeof dh);
    if (r) return -1;
    const uint8_t *ct = in + NOISE_KEY_LEN;
    size_t ct_len = in_len - NOISE_KEY_LEN;
    size_t plen = ct_len - NOISE_TAG_LEN;
    if (plen > cap) return -1;
    /* DecryptAndHash: decrypt with the current h as AD, then MixHash(ciphertext). */
    uint8_t h_ad[HASHLEN], none = 0;
    memcpy(h_ad, hs->h, HASHLEN);
    if (mix_hash(hs, ct, ct_len)) return -1;
    if (cipher_decrypt_ad(&hs->cs, h_ad, HASHLEN, ct, ct_len, plen ? payload : &none)) return -1;
    if (payload_len) *payload_len = plen;
    /* Split */
    uint8_t k1[HASHLEN], k2[HASHLEN];
    r = hkdf(hs->ck, NULL, 0, k1, k2, NULL);
    if (!r) {
        memset(tx, 0, sizeof *tx);
        memset(rx, 0, sizeof *rx);
        memcpy(tx->k, k1, NOISE_KEY_LEN);
        memcpy(rx->k, k2, NOISE_KEY_LEN);
        tx->has_k = rx->has_k = true;
    }
    mbedtls_platform_zeroize(k1, sizeof k1);
    mbedtls_platform_zeroize(k2, sizeof k2);
    /* Wipe everything but h. */
    mbedtls_platform_zeroize(hs->ck, sizeof hs->ck);
    mbedtls_platform_zeroize(hs->psk, sizeof hs->psk);
    mbedtls_platform_zeroize(hs->e_priv, sizeof hs->e_priv);
    noise_cipher_wipe(&hs->cs);
    hs->e_set = false;
    return r ? -1 : 0;
}

const uint8_t *noise_handshake_hash(const noise_hs_t *hs)
{
    return hs->h;
}
