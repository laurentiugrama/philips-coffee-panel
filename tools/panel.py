#!/usr/bin/env python3
"""Talks to the panel's USB test console (firmware/main/services/console.c).

  panel.py [-p PORT] log SECONDS            prints the panel's log
  panel.py [-p PORT] cmd "nav lights" ...   sends commands, one after the other
  panel.py [-p PORT] shot out.png           saves what LVGL drew (not a photo of the glass)
  panel.py [-p PORT] run script.txt outdir  runs a script: one command per line, "shot name" saves outdir/name.png,
                                            "wait 500" waits

Needs pyserial. The port stays open with DTR and RTS low; on macOS opening it still resets the ESP32-S3
(docs/hardware.md of the room panel), so every action first waits until the console answers after the boot.
"""
import argparse, base64, glob, pathlib, struct, sys, time, zlib
import serial

DEFAULT_PORT = "/dev/cu.usbmodem1101"


def open_port(port):
    port = port or (DEFAULT_PORT if pathlib.Path(DEFAULT_PORT).exists() else next(iter(glob.glob("/dev/cu.usbmodem*")), None))
    if not port:
        sys.exit("no panel on USB")
    s = serial.Serial()
    s.port, s.baudrate, s.timeout = port, 115200, 0.2
    s.dtr = s.rts = False
    s.open()
    wait_ready(s)
    return s


def wait_ready(s, timeout=15):
    """the board restarts when the port opens: ask until the console answers"""
    end = time.time() + timeout
    while time.time() < end:
        s.reset_input_buffer()
        s.write(b"ver\n")
        t = time.time() + 1
        buf = b""
        while time.time() < t:
            buf += s.read(4096)
            if b"ok ver" in buf:
                return
    sys.exit("the panel's console does not answer")


def write_png(path, w, h, raw):
    rows = bytearray()
    for y in range(h):
        rows.append(0)
        row = raw[y * w * 2 : (y + 1) * w * 2]
        for x in range(0, len(row), 2):
            v = row[x] | row[x + 1] << 8
            rows += bytes(((v >> 11) * 255 // 31, ((v >> 5) & 63) * 255 // 63, (v & 31) * 255 // 31))

    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(bytes(rows), 6)) + chunk(b"IEND", b"")
    pathlib.Path(path).write_bytes(png)


def send(s, cmd, timeout=6):
    s.reset_input_buffer()
    s.write((cmd + "\n").encode())
    end = time.time() + timeout
    buf = b""
    want = b"ok " + cmd.split()[0].encode()
    while time.time() < end:
        buf += s.read(4096)
        if want in buf:
            return buf.decode("utf8", "replace")
    print(f"no reply to: {cmd}", file=sys.stderr)
    return buf.decode("utf8", "replace")


def shot(s, path):
    s.reset_input_buffer()
    s.write(b"shot\n")
    end = time.time() + 20
    buf = b""
    while time.time() < end and b">>SHOT" not in buf:
        buf += s.read(65536)
    data, w, h = b"", 480, 320
    for line in buf.split(b"\n"):
        line = line.strip()
        if line.startswith(b"B64:"):
            data += base64.b64decode(line[4:])
    if len(data) != w * h * 2:
        sys.exit(f"incomplete frame: {len(data)} bytes")
    write_png(path, w, h, data)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("-p", "--port")
    ap.add_argument("action", choices=["log", "cmd", "shot", "run"])
    ap.add_argument("args", nargs="*")
    a = ap.parse_args()
    s = open_port(a.port)
    if a.action == "log":
        end = time.time() + float(a.args[0])
        while time.time() < end:
            d = s.read(4096)
            if d:
                sys.stdout.write(d.decode("utf8", "replace"))
                sys.stdout.flush()
    elif a.action == "cmd":
        for c in a.args:
            print(send(s, c).strip())
    elif a.action == "shot":
        shot(s, a.args[0])
    else:
        out = pathlib.Path(a.args[1])
        out.mkdir(parents=True, exist_ok=True)
        for line in pathlib.Path(a.args[0]).read_text().splitlines():
            line = line.strip()
            if not line or line.startswith("#"):
                continue
            if line.startswith("shot "):
                shot(s, out / (line.split()[1] + ".png"))
            elif line.startswith("wait "):
                time.sleep(int(line.split()[1]) / 1000)
            else:
                reply = send(s, line)
                if line == "mem":
                    print(reply.strip())


main()
