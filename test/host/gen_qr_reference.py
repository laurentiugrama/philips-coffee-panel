#!/usr/bin/env python3
"""Writes test/host/qr_reference.txt, the reference for test_qr.

  pip install qrcodegen qrcode zxing-cpp numpy
  python3 test/host/gen_qr_reference.py > test/host/qr_reference.txt

The matrices come from qrcodegen (Project Nayuki's reference encoder). For each string and error level: the matrix
with the mask its penalty rule picks ("auto"), then one per forced mask 0..7. Every forced-mask matrix is also checked
against python-qrcode (the same bits), and every matrix is decoded back to its text with zxing-cpp.
Block format: "Q <ecc> <mask|auto> <version> <size> <text>" then <size> rows of 0/1 (1 = dark).

Not python-qrcode for "auto": its mask penalty differs from ISO/IEC 18004 §8.8.2 and picks another mask for ECC L.
Not segno: when the terminator ends on a byte boundary, segno 1.6 adds a 0x00 codeword before the 0xEC/0x11 pad
codewords (scanners read it, but it is not §7.4.10).
"""
import sys

import numpy as np
import qrcode
import zxingcpp
from qrcode import constants
from qrcodegen import QrCode, QrSegment

STRINGS = ["WIFI:T:nopass;S:CoffeePanel-1A2B;;", "http://coffee-panel-1a2b.local/"]
LEVELS = {"L": (QrCode.Ecc.LOW, constants.ERROR_CORRECT_L), "M": (QrCode.Ecc.MEDIUM, constants.ERROR_CORRECT_M)}


def decode_check(m, text):
    a = np.pad(np.array(m, dtype=np.uint8), 4)
    img = np.kron((1 - a) * 255, np.ones((6, 6), dtype=np.uint8)).astype(np.uint8)
    got = [r.text for r in zxingcpp.read_barcodes(img)]
    if got != [text]:
        sys.exit("decode check failed for %r: %r" % (text, got))


def qrcode_matrix(text, version, level, mask):
    q = qrcode.QRCode(version=version, error_correction=level, border=0, mask_pattern=mask)
    q.add_data(text.encode(), optimize=0)
    q.make(fit=False)
    return [[1 if b else 0 for b in r] for r in q.get_matrix()]


for text in STRINGS:
    for name, (ecc, level) in LEVELS.items():
        for mask in [None] + list(range(8)):
            q = QrCode.encode_segments([QrSegment.make_bytes(text.encode())], ecc, boostecl=False,
                                       mask=-1 if mask is None else mask)
            n = q.get_size()
            m = [[1 if q.get_module(x, y) else 0 for x in range(n)] for y in range(n)]
            decode_check(m, text)
            if mask is not None and m != qrcode_matrix(text, q.get_version(), level, mask):
                sys.exit("qrcodegen and python-qrcode differ for %r %s mask %d" % (text, name, mask))
            print("Q %s %s %d %d %s" % (name, "auto" if mask is None else mask, q.get_version(), n, text))
            for r in m:
                print("".join(map(str, r)))
