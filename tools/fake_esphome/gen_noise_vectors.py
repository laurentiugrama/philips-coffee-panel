#!/usr/bin/env python3
"""Generates Noise_NNpsk0_25519_ChaChaPoly_SHA256 test vectors for test/host/test_noise_vectors.c.

Uses the `noiseprotocol` package (the reference Python implementation, checked
against the cacophony vectors) with fixed ephemeral keys, so the C code can be
checked byte for byte. Output format: one `key hex` pair per line, vectors split
by a blank line.

    python3 tools/fake_esphome/gen_noise_vectors.py > test/host/noise_vectors.txt
"""
import hashlib

from noise.connection import Keypair, NoiseConnection

NAME = b"Noise_NNpsk0_25519_ChaChaPoly_SHA256"


def det(label, n=32):
    """Deterministic bytes from a label, so the fixture is reproducible."""
    out = b""
    i = 0
    while len(out) < n:
        out += hashlib.sha256(f"{label}:{i}".encode()).digest()
        i += 1
    return out[:n]


def vector(idx, prologue, p1, p2, transport):
    psk = det(f"psk{idx}")
    ie = det(f"init_e{idx}")
    re = det(f"resp_e{idx}")
    ini = NoiseConnection.from_name(NAME)
    ini.set_as_initiator()
    ini.set_psks(psk)
    ini.set_prologue(prologue)
    ini.set_keypair_from_private_bytes(Keypair.EPHEMERAL, ie)
    ini.start_handshake()
    res = NoiseConnection.from_name(NAME)
    res.set_as_responder()
    res.set_psks(psk)
    res.set_prologue(prologue)
    res.set_keypair_from_private_bytes(Keypair.EPHEMERAL, re)
    res.start_handshake()

    lines = [
        ("prologue", prologue),
        ("psk", psk),
        ("init_ephemeral", ie),
        ("resp_ephemeral", re),
    ]
    m1 = ini.write_message(p1)
    assert res.read_message(m1) == p1
    lines += [("msg1_payload", p1), ("msg1_ciphertext", m1)]
    m2 = res.write_message(p2)
    assert ini.read_message(m2) == p2
    lines += [("msg2_payload", p2), ("msg2_ciphertext", m2)]
    assert ini.handshake_finished and res.handshake_finished
    lines.append(("handshake_hash", ini.get_handshake_hash()))
    for i, (direction, payload) in enumerate(transport):
        if direction == "i2r":
            c = ini.encrypt(payload)
            assert res.decrypt(c) == payload
        else:
            c = res.encrypt(payload)
            assert ini.decrypt(c) == payload
        lines += [(f"{direction}_payload", payload), (f"{direction}_ciphertext", c)]
    return "\n".join(f"{k} {v.hex() if v else '-'}" for k, v in lines)


def main():
    api_prologue = b"NoiseAPIInit\x00\x00"
    vectors = [
        vector(0, api_prologue, b"", b"",
               [("i2r", bytes.fromhex("00010000")), ("r2i", bytes.fromhex("0002000b0a09") + b"fake-dev"),
                ("i2r", b"x" * 300), ("r2i", b""), ("r2i", det("r", 200))]),
        vector(1, b"", b"hello", b"world!",
               [("i2r", b"a"), ("i2r", b"bb"), ("r2i", b"ccc"), ("i2r", det("big", 1000))]),
        vector(2, b"another prologue", det("p1", 40), b"",
               [("r2i", b"first"), ("i2r", b"second")]),
    ]
    print("\n\n".join(vectors))


if __name__ == "__main__":
    main()
