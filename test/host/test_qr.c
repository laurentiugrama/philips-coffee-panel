/* test_qr: firmware/main/ui/qr.c against the matrices of qrcodegen (Project Nayuki) (test/host/qr_reference.txt,
   test/host/gen_qr_reference.py): every forced mask, and the mask picked by the penalty rule. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "qr.h"

int main(int argc, char **argv)
{
    const char *path = argc > 1 ? argv[1] : "test/host/qr_reference.txt";
    FILE *f = fopen(path, "r");
    if (!f) {
        fprintf(stderr, "test_qr: cannot open %s\n", path);
        return 1;
    }
    char line[256];
    int blocks = 0, fails = 0;
    while (fgets(line, sizeof line, f)) {
        char ecc_c, mask_s[8];
        int ver, size, off = 0;
        if (sscanf(line, "Q %c %7s %d %d %n", &ecc_c, mask_s, &ver, &size, &off) != 4 || !off) continue;
        char *text = line + off;
        text[strcspn(text, "\r\n")] = 0;
        int mask = strcmp(mask_s, "auto") ? atoi(mask_s) : -1;
        qr_t q;
        bool ok = qr_encode(&q, text, ecc_c == 'L' ? QR_ECC_L : QR_ECC_M, mask);
        int bad = !ok || q.size != size || q.version != ver;
        for (int y = 0; y < size; y++) {
            char row[64];
            if (!fgets(row, sizeof row, f)) {
                fprintf(stderr, "test_qr: %s is cut short\n", path);
                return 1;
            }
            for (int x = 0; x < size && !bad; x++) bad |= (row[x] == '1') != qr_get(&q, x, y);
        }
        blocks++;
        if (bad) {
            fails++;
            fprintf(stderr, "test_qr FAIL: \"%s\" ECC %c mask %s (got version %d size %d mask %d)\n", text, ecc_c, mask_s, q.version,
                    q.size, q.mask);
        }
    }
    fclose(f);
    qr_t q;
    char longer[120];
    memset(longer, 'a', sizeof longer - 1);
    longer[sizeof longer - 1] = 0;
    if (qr_encode(&q, longer, QR_ECC_M, -1) || q.size) {
        fprintf(stderr, "test_qr FAIL: 119 bytes do not fit version 5 M, yet encoded\n");
        fails++;
    }
    if (!blocks) {
        fprintf(stderr, "test_qr: no reference blocks in %s\n", path);
        return 1;
    }
    printf("test_qr: %d of %d matrices match the reference%s\n", blocks - fails, blocks, fails ? "" : ", too-long text refused");
    return fails != 0;
}
