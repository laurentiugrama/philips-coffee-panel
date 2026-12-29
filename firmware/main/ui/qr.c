/* QR Code encoder, byte mode, versions 1-5, ECC L/M (ISO/IEC 18004:2015). Layout after Project Nayuki's
   reference algorithm (MIT): function patterns, Reed-Solomon over GF(256)/0x11D, zigzag placement, mask penalty. */
#include "qr.h"
#include <stdlib.h>
#include <string.h>

/* index [ecc][version] (version 0 unused) */
static const uint8_t ECC_PER_BLOCK[2][QR_MAX_VERSION + 1] = {{0, 7, 10, 15, 20, 26}, {0, 10, 16, 26, 18, 24}};
static const uint8_t NUM_BLOCKS[2][QR_MAX_VERSION + 1] = {{0, 1, 1, 1, 1, 1}, {0, 1, 1, 1, 2, 2}};
static const uint8_t FORMAT_ECC[2] = {1, 0}; /* format bits of L and M */

#define MAX_CW 134 /* raw codewords of version 5 */
#define MAP_BYTES ((QR_MAX_SIZE * QR_MAX_SIZE + 7) / 8)

typedef struct {
    qr_t *q;
    uint8_t fn[MAP_BYTES]; /* function modules (not data, not masked) */
} ctx_t;

static int raw_modules(int ver)
{
    int r = (16 * ver + 128) * ver + 64;
    if (ver >= 2) {
        int na = ver / 7 + 2;
        r -= (25 * na - 10) * na - 55;
    }
    return r;
}
static int data_codewords(int ver, qr_ecc_t e) { return raw_modules(ver) / 8 - ECC_PER_BLOCK[e][ver] * NUM_BLOCKS[e][ver]; }

static bool bit_get(const uint8_t *b, int i) { return (b[i >> 3] >> (7 - (i & 7))) & 1; }
static void bit_put(uint8_t *b, int i, bool v)
{
    if (v) {
        b[i >> 3] |= (uint8_t)(0x80 >> (i & 7));
    } else {
        b[i >> 3] &= (uint8_t)~(0x80 >> (i & 7));
    }
}

bool qr_get(const qr_t *q, int x, int y)
{
    if (x < 0 || y < 0 || x >= q->size || y >= q->size) return false;
    return bit_get(q->bits, y * q->size + x);
}
static void set_mod(qr_t *q, int x, int y, bool dark) { bit_put(q->bits, y * q->size + x, dark); }
static void set_fn(ctx_t *c, int x, int y, bool dark)
{
    set_mod(c->q, x, y, dark);
    bit_put(c->fn, y * c->q->size + x, true);
}
static bool is_fn(const ctx_t *c, int x, int y) { return bit_get(c->fn, y * c->q->size + x); }

/* ---- Reed-Solomon ---- */
static uint8_t gf_mul(uint8_t x, uint8_t y)
{
    int z = 0;
    for (int i = 7; i >= 0; i--) {
        z = (z << 1) ^ ((z >> 7) * 0x11D);
        z ^= ((y >> i) & 1) * x;
    }
    return (uint8_t)z;
}
static void rs_divisor(int deg, uint8_t *res)
{
    memset(res, 0, (size_t)deg);
    res[deg - 1] = 1;
    uint8_t root = 1;
    for (int i = 0; i < deg; i++) {
        for (int j = 0; j < deg; j++) {
            res[j] = gf_mul(res[j], root);
            if (j + 1 < deg) res[j] ^= res[j + 1];
        }
        root = gf_mul(root, 0x02);
    }
}
static void rs_remainder(const uint8_t *data, int n, const uint8_t *div, int deg, uint8_t *res)
{
    memset(res, 0, (size_t)deg);
    for (int i = 0; i < n; i++) {
        uint8_t f = data[i] ^ res[0];
        memmove(res, res + 1, (size_t)(deg - 1));
        res[deg - 1] = 0;
        for (int j = 0; j < deg; j++) res[j] ^= gf_mul(div[j], f);
    }
}

/* ---- function patterns ---- */
static void finder(ctx_t *c, int x, int y)
{
    int n = c->q->size;
    for (int dy = -4; dy <= 4; dy++) {
        for (int dx = -4; dx <= 4; dx++) {
            int d = abs(dx) > abs(dy) ? abs(dx) : abs(dy), xx = x + dx, yy = y + dy;
            if (xx >= 0 && xx < n && yy >= 0 && yy < n) set_fn(c, xx, yy, d != 2 && d != 4);
        }
    }
}
static void alignment(ctx_t *c, int x, int y)
{
    for (int dy = -2; dy <= 2; dy++) {
        for (int dx = -2; dx <= 2; dx++) {
            int d = abs(dx) > abs(dy) ? abs(dx) : abs(dy);
            set_fn(c, x + dx, y + dy, d != 1);
        }
    }
}
static void format_bits(ctx_t *c, qr_ecc_t e, int mask)
{
    int n = c->q->size;
    int data = FORMAT_ECC[e] << 3 | mask, rem = data;
    for (int i = 0; i < 10; i++) rem = (rem << 1) ^ ((rem >> 9) * 0x537);
    int bits = (data << 10 | rem) ^ 0x5412;
#define FB(i) (((bits) >> (i)) & 1)
    for (int i = 0; i <= 5; i++) set_fn(c, 8, i, FB(i));
    set_fn(c, 8, 7, FB(6));
    set_fn(c, 8, 8, FB(7));
    set_fn(c, 7, 8, FB(8));
    for (int i = 9; i < 15; i++) set_fn(c, 14 - i, 8, FB(i));
    for (int i = 0; i < 8; i++) set_fn(c, n - 1 - i, 8, FB(i));
    for (int i = 8; i < 15; i++) set_fn(c, 8, n - 15 + i, FB(i));
#undef FB
    set_fn(c, 8, n - 8, true); /* the dark module */
}
static void function_patterns(ctx_t *c, qr_ecc_t e)
{
    int n = c->q->size;
    for (int i = 0; i < n; i++) {
        set_fn(c, 6, i, i % 2 == 0);
        set_fn(c, i, 6, i % 2 == 0);
    }
    finder(c, 3, 3);
    finder(c, n - 4, 3);
    finder(c, 3, n - 4);
    if (c->q->version >= 2) alignment(c, n - 7, n - 7); /* versions 2-6: one pattern, the others overlap finders */
    format_bits(c, e, 0); /* reserves the area; written again with the mask */
}

/* ---- data ---- */
static void place(ctx_t *c, const uint8_t *cw, int n_cw)
{
    int n = c->q->size, i = 0;
    for (int right = n - 1; right >= 1; right -= 2) {
        if (right == 6) right = 5;
        for (int v = 0; v < n; v++) {
            for (int j = 0; j < 2; j++) {
                int x = right - j;
                bool up = ((right + 1) & 2) == 0;
                int y = up ? n - 1 - v : v;
                if (!is_fn(c, x, y) && i < n_cw * 8) {
                    set_mod(c->q, x, y, bit_get(cw, i));
                    i++;
                }
            }
        }
    }
}
static bool mask_bit(int m, int x, int y)
{
    switch (m) {
    case 0: return (x + y) % 2 == 0;
    case 1: return y % 2 == 0;
    case 2: return x % 3 == 0;
    case 3: return (x + y) % 3 == 0;
    case 4: return (x / 3 + y / 2) % 2 == 0;
    case 5: return x * y % 2 + x * y % 3 == 0;
    case 6: return (x * y % 2 + x * y % 3) % 2 == 0;
    default: return ((x + y) % 2 + x * y % 3) % 2 == 0;
    }
}
static void apply_mask(ctx_t *c, int m) /* XOR: applying it twice undoes it */
{
    int n = c->q->size;
    for (int y = 0; y < n; y++) {
        for (int x = 0; x < n; x++) {
            if (!is_fn(c, x, y) && mask_bit(m, x, y)) set_mod(c->q, x, y, !qr_get(c->q, x, y));
        }
    }
}

/* ---- penalty ---- */
static void hist_add(int run, int *h, int n)
{
    if (h[0] == 0) run += n; /* the light border before the first run */
    memmove(h + 1, h, 6 * sizeof(int));
    h[0] = run;
}
static int hist_count(const int *h)
{
    int n = h[1];
    bool core = n > 0 && h[2] == n && h[3] == n * 3 && h[4] == n && h[5] == n;
    return (core && h[0] >= n * 4 && h[6] >= n) + (core && h[6] >= n * 4 && h[0] >= n);
}
static int hist_end(bool dark, int run, int *h, int n)
{
    if (dark) {
        hist_add(run, h, n);
        run = 0;
    }
    run += n; /* the light border after the last run */
    hist_add(run, h, n);
    return hist_count(h);
}
static long penalty(const qr_t *q)
{
    int n = q->size;
    long p = 0;
    for (int pass = 0; pass < 2; pass++) { /* rows, then columns */
        for (int a = 0; a < n; a++) {
            bool col = false;
            int run = 0, h[7] = {0};
            for (int b = 0; b < n; b++) {
                bool m = pass ? qr_get(q, a, b) : qr_get(q, b, a);
                if (m == col) {
                    run++;
                    if (run == 5) p += 3;
                    else if (run > 5) p++;
                } else {
                    hist_add(run, h, n);
                    if (!col) p += hist_count(h) * 40;
                    col = m;
                    run = 1;
                }
            }
            p += hist_end(col, run, h, n) * 40;
        }
    }
    int dark = 0;
    for (int y = 0; y < n; y++) {
        for (int x = 0; x < n; x++) {
            bool m = qr_get(q, x, y);
            dark += m;
            if (x < n - 1 && y < n - 1 && m == qr_get(q, x + 1, y) && m == qr_get(q, x, y + 1) && m == qr_get(q, x + 1, y + 1))
                p += 3;
        }
    }
    int total = n * n;
    int k = (abs(dark * 20 - total * 10) + total - 1) / total - 1;
    p += k * 10;
    return p;
}

bool qr_encode(qr_t *q, const char *text, qr_ecc_t e, int mask)
{
    memset(q, 0, sizeof *q);
    size_t len = strlen(text);
    int ver = 1;
    while (ver <= QR_MAX_VERSION && 4 + 8 + 8 * (int)len > data_codewords(ver, e) * 8) ver++;
    if (ver > QR_MAX_VERSION || len > 255) return false;

    /* data codewords: mode 0100, 8-bit count, the bytes, terminator, pad bytes */
    int ndc = data_codewords(ver, e), nbits = 0;
    uint8_t dat[MAX_CW] = {0};
#define PUT(v, nb)                                                                                                      \
    do {                                                                                                                \
        for (int _i = (nb) - 1; _i >= 0; _i--) bit_put(dat, nbits++, ((v) >> _i) & 1);                                \
    } while (0)
    PUT(4, 4);
    PUT((int)len, 8);
    for (size_t i = 0; i < len; i++) PUT((uint8_t)text[i], 8);
    int term = ndc * 8 - nbits < 4 ? ndc * 8 - nbits : 4;
    PUT(0, term);
    PUT(0, (8 - nbits % 8) % 8);
    for (int pad = 0xEC; nbits < ndc * 8; pad ^= 0xEC ^ 0x11) PUT(pad, 8);
#undef PUT

    /* blocks with their error correction, interleaved */
    int nb = NUM_BLOCKS[e][ver], eb = ECC_PER_BLOCK[e][ver], raw = raw_modules(ver) / 8;
    int n_short = nb - raw % nb, short_len = raw / nb; /* block length incl. ECC */
    uint8_t div[32], ecc[2][32], all[MAX_CW];
    rs_divisor(eb, div);
    int off[2], dlen[2];
    for (int i = 0, k = 0; i < nb; i++) {
        dlen[i] = short_len - eb + (i < n_short ? 0 : 1);
        off[i] = k;
        rs_remainder(dat + k, dlen[i], div, eb, ecc[i]);
        k += dlen[i];
    }
    int na = 0, maxd = dlen[nb - 1];
    for (int i = 0; i < maxd; i++)
        for (int b = 0; b < nb; b++)
            if (i < dlen[b]) all[na++] = dat[off[b] + i];
    for (int i = 0; i < eb; i++)
        for (int b = 0; b < nb; b++) all[na++] = ecc[b][i];

    ctx_t c = {.q = q};
    q->version = (uint8_t)ver;
    q->size = (uint8_t)(17 + 4 * ver);
    function_patterns(&c, e);
    place(&c, all, na);
    if (mask < 0) {
        long best = -1;
        for (int m = 0; m < 8; m++) {
            apply_mask(&c, m);
            format_bits(&c, e, m);
            long p = penalty(q);
            if (best < 0 || p < best) {
                best = p;
                mask = m;
            }
            apply_mask(&c, m);
        }
    }
    apply_mask(&c, mask);
    format_bits(&c, e, mask);
    q->mask = (uint8_t)mask;
    return true;
}
