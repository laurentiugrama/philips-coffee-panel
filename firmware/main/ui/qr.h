#pragma once
/* Small QR Code encoder (ISO/IEC 18004): byte mode, error correction L or M, versions 1 to 5 (up to 84 bytes at M).
   Enough for "WIFI:T:nopass;S:CoffeePanel-XXXX;;" and "http://<hostname>.local/". Plain C, no LVGL: host tested. */
#include <stdbool.h>
#include <stdint.h>

#define QR_MAX_VERSION 5
#define QR_MAX_SIZE (17 + 4 * QR_MAX_VERSION) /* 37 modules */

typedef enum { QR_ECC_L, QR_ECC_M } qr_ecc_t;

typedef struct {
    uint8_t size;    /* modules per side, 21 .. 37; 0: nothing encoded */
    uint8_t version; /* 1 .. 5 */
    uint8_t mask;    /* 0 .. 7 */
    uint8_t bits[(QR_MAX_SIZE * QR_MAX_SIZE + 7) / 8]; /* row by row, 1 = dark */
} qr_t;

/* text in the smallest version that holds it; mask -1 picks the one with the lowest penalty (§8.8.2), 0..7 forces it.
   false (q->size 0): too long. */
bool qr_encode(qr_t *q, const char *text, qr_ecc_t ecc, int mask);
bool qr_get(const qr_t *q, int x, int y); /* x column, y row; outside: light */
