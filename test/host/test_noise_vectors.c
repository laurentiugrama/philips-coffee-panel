/* Noise NNpsk0 initiator against vectors made by the reference Python implementation
 * (tools/fake_esphome/gen_noise_vectors.py -> test/host/noise_vectors.txt). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <unistd.h>

#include "noise.h"

static int fails;
#define CHECK(c)                                                         \
    do {                                                                 \
        if (!(c)) {                                                      \
            fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); \
            fails++;                                                     \
        }                                                                \
    } while (0)

static int host_rng(void *ctx, unsigned char *out, size_t len)
{
    (void)ctx;
    for (size_t i = 0; i < len; i += 256) /* getentropy: macOS, glibc >= 2.25 */
        if (getentropy(out + i, len - i < 256 ? len - i : 256)) return -1;
    return 0;
}

#define MAXF 24
#define MAXB 1100
typedef struct {
    char key[32];
    uint8_t val[MAXB];
    size_t len;
} field_t;

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static size_t unhex(const char *s, uint8_t *out)
{
    if (s[0] == '-') return 0;
    size_t n = 0;
    while (hexval(s[0]) >= 0 && hexval(s[1]) >= 0) {
        out[n++] = (uint8_t)(hexval(s[0]) << 4 | hexval(s[1]));
        s += 2;
    }
    return n;
}

static const field_t *get(const field_t *f, int n, const char *k)
{
    for (int i = 0; i < n; i++)
        if (!strcmp(f[i].key, k)) return &f[i];
    fprintf(stderr, "missing field %s\n", k);
    exit(1);
}

static void run_vector(const field_t *f, int n, int idx)
{
    const field_t *prologue = get(f, n, "prologue"), *psk = get(f, n, "psk"), *ie = get(f, n, "init_ephemeral");
    const field_t *p1 = get(f, n, "msg1_payload"), *m1 = get(f, n, "msg1_ciphertext");
    const field_t *p2 = get(f, n, "msg2_payload"), *m2 = get(f, n, "msg2_ciphertext");
    const field_t *hh = get(f, n, "handshake_hash");

    noise_hs_t hs;
    CHECK(psk->len == 32 && ie->len == 32);
    CHECK(noise_init(&hs, psk->val, prologue->val, prologue->len, host_rng, NULL) == 0);
    CHECK(noise_set_ephemeral(&hs, ie->val) == 0);
    uint8_t out[MAXB];
    size_t olen = 0;
    CHECK(noise_write_msg1(&hs, p1->val, p1->len, out, sizeof out, &olen) == 0);
    CHECK(olen == m1->len && !memcmp(out, m1->val, olen));

    uint8_t pay[MAXB];
    size_t plen = 99;
    noise_cipher_t tx, rx;
    /* A flipped bit in msg2 must fail the MAC (on a copy of the state). */
    {
        noise_hs_t bad = hs;
        uint8_t m2b[MAXB];
        memcpy(m2b, m2->val, m2->len);
        m2b[m2->len - 1] ^= 1;
        noise_cipher_t t2, r2;
        CHECK(noise_read_msg2(&bad, m2b, m2->len, pay, sizeof pay, &plen, &t2, &r2) < 0);
    }
    CHECK(noise_read_msg2(&hs, m2->val, m2->len, pay, sizeof pay, &plen, &tx, &rx) == 0);
    CHECK(plen == p2->len && !memcmp(pay, p2->val, plen));
    CHECK(!memcmp(noise_handshake_hash(&hs), hh->val, 32));

    for (int i = 0; i < n; i++) {
        bool i2r = !strcmp(f[i].key, "i2r_payload"), r2i = !strcmp(f[i].key, "r2i_payload");
        if (!i2r && !r2i) continue;
        const field_t *pt = &f[i], *ct = &f[i + 1];
        uint8_t buf[MAXB];
        if (i2r) {
            memcpy(buf, pt->val, pt->len); /* in place */
            CHECK(noise_encrypt(&tx, buf, pt->len, buf) == 0);
            CHECK(ct->len == pt->len + 16 && !memcmp(buf, ct->val, ct->len));
        } else {
            memcpy(buf, ct->val, ct->len);
            CHECK(noise_decrypt(&rx, buf, ct->len, buf) == 0);
            CHECK(!memcmp(buf, pt->val, pt->len));
        }
    }
    /* Replay of the last r2i message fails: the nonce moved on. */
    uint8_t buf[MAXB];
    const field_t *last = NULL;
    for (int i = 0; i < n; i++)
        if (!strcmp(f[i].key, "r2i_ciphertext")) last = &f[i];
    if (last) CHECK(noise_decrypt(&rx, last->val, last->len, buf) < 0);
    printf("  vector %d ok\n", idx);
}

int main(int argc, char **argv)
{
    const char *path = argc > 1 ? argv[1] : "test/host/noise_vectors.txt";
    FILE *fp = fopen(path, "r");
    if (!fp) {
        perror(path);
        return 1;
    }
    static field_t f[MAXF];
    static char line[2 * MAXB + 64];
    int n = 0, vectors = 0;
    for (;;) {
        char *l = fgets(line, sizeof line, fp);
        if (!l || l[0] == '\n') {
            if (n) run_vector(f, n, vectors++);
            n = 0;
            if (!l) break;
            continue;
        }
        char *sp = strchr(l, ' ');
        if (!sp || n == MAXF) return 1;
        *sp = 0;
        snprintf(f[n].key, sizeof f[n].key, "%s", l);
        f[n].len = unhex(sp + 1, f[n].val);
        n++;
    }
    fclose(fp);
    CHECK(vectors == 3);
    printf("test_noise_vectors: %d vectors, %s\n", vectors, fails ? "FAIL" : "ok");
    return fails ? 1 : 0;
}
