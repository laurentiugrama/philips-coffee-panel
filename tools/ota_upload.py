#!/usr/bin/env python3
"""Sends a firmware build to the panel over Wi-Fi (POST /ota, firmware/main/services/ota.c and web.c).

  ota_upload.py [firmware.bin] [--force]

Usually run through PlatformIO: cd firmware && pio run -t ota (builds first).
Reads OTA_HOST, OTA_IP and OTA_PASSWORD from firmware/panel.conf; the password is never printed.
Tries OTA_HOST (coffee-panel.local) first and OTA_IP when the name does not answer, then waits until the
panel runs the new build and has confirmed it (a build that cannot reach Home Assistant rolls back).
"""
import http.client, json, pathlib, shutil, socket, sys, time

ROOT = pathlib.Path(__file__).resolve().parent.parent
PORT = 80  # the web settings server (firmware/main/services/web.c); /ota accepts X-Panel-Key = OTA_PASSWORD
DESC = 32  # esp_app_desc_t follows the 24-byte image header and the 8-byte first segment header
SHA = DESC + 144  # app_elf_sha256 inside esp_app_desc_t


def conf():
    values = {}
    path = ROOT / "firmware" / "panel.conf"
    if not path.exists():
        sys.exit("firmware/panel.conf not found (copy panel.conf.example)")
    for line in path.read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if line and not line.startswith("#") and "=" in line:
            k, v = line.split("=", 1)
            values[k.strip()] = v.strip()
    return values


def keep_elf(image_path, build):
    """a copy of each build sent, firmware/elf/<build>.elf (git-ignored), so that the addresses of a crash (/status)
    can be turned into lines of code with addr2line; the newest 8 are kept"""
    elf = image_path.with_suffix(".elf")
    if not elf.exists():
        return
    store = ROOT / "firmware" / "elf"
    store.mkdir(exist_ok=True)
    target = store / f"{build}.elf"
    if not target.exists():
        shutil.copy2(elf, target)
    for old in sorted(store.glob("*.elf"), key=lambda p: p.stat().st_mtime)[:-8]:
        old.unlink()


def version(host, key=None, timeout=3):
    """The panel's /version; with the key it also reports its Wi-Fi signal and channel."""
    c = http.client.HTTPConnection(host, PORT, timeout=timeout)
    try:
        c.request("GET", "/version", headers={"X-Panel-Key": key} if key else {})
        r = c.getresponse()
        return json.loads(r.read()) if r.status == 200 else None
    except (OSError, ValueError):
        return None
    finally:
        c.close()


def find_panel(cfg):
    for name in (cfg.get("OTA_HOST"), cfg.get("OTA_IP")):
        if not name:
            continue
        try:
            # IPv4 only: the panel has no IPv6 address, and asking for one costs macOS a 5 s mDNS timeout
            host = socket.getaddrinfo(name, PORT, socket.AF_INET)[0][4][0]
        except OSError:
            print(f"{name}: not found")
            continue
        v = version(host, cfg.get("OTA_PASSWORD"))
        if v:
            return f"{name} ({host})" if host != name else host, host, v
        print(f"{name}: no answer")
    sys.exit("panel not found: check OTA_HOST / OTA_IP in panel.conf and that the panel is on")


def upload(host, key, image):
    """True when written; False when the transfer broke (the panel throws the partial image away)."""
    c = http.client.HTTPConnection(host, PORT, timeout=60)
    try:
        c.putrequest("POST", "/ota")
        c.putheader("Content-Type", "application/octet-stream")
        c.putheader("Content-Length", str(len(image)))
        c.putheader("X-Panel-Key", key)
        c.putheader("X-Coffee-Panel", "1")  # a state-changing request (the panel refuses POSTs without it)
        c.endheaders()
        step, shown = 16384, 0
        for i in range(0, len(image), step):
            c.send(image[i : i + step])
            pct = min(100, (i + step) * 100 // len(image))
            if pct >= shown + 25:
                shown = pct - pct % 25
                print(f"  sent {shown} %", flush=True)
        r = c.getresponse()
        text = r.read().decode(errors="replace").strip()
    except OSError as e:
        print(f"  transfer broke: {e}")
        return False
    finally:
        c.close()
    if r.status in (400, 401):
        sys.exit(f"panel refused the update ({r.status}): {text}")
    if r.status != 200:
        print(f"  panel stopped the update ({r.status}): {text}")
        return False
    return True


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    force = "--force" in sys.argv
    image_path = pathlib.Path(args[0]) if args else ROOT / "firmware" / ".pio" / "build" / "jc3248w535" / "firmware.bin"
    image = image_path.read_bytes()
    sha = image[SHA : SHA + 32].hex()
    # the panel reports the first 9 hex digits (CONFIG_APP_RETRIEVE_LEN_ELF_SHA)
    same = lambda v: bool(v) and len(v["sha"]) >= 8 and sha.startswith(v["sha"])
    cfg = conf()
    if not cfg.get("OTA_PASSWORD"):
        sys.exit("OTA_PASSWORD is empty in panel.conf")
    label, host, before = find_panel(cfg)
    wifi = f", Wi-Fi {before['rssi']} dBm on channel {before['channel']}" if "rssi" in before else ""
    print(f"panel at {label}: build {before['build']} ({before['sha']}) on {before['partition']}{wifi}")
    if same(before) and not force:
        sys.exit("the panel already runs this build (--force sends it again)")
    print(f"sending {image_path.name}, {len(image) // 1024} KB, build {sha[:9]}")
    keep_elf(image_path, sha[:9])
    for attempt in range(1, 4):
        t0 = time.time()
        if upload(host, cfg["OTA_PASSWORD"], image):
            break
        if attempt == 3:
            sys.exit("the update did not get through 3 times: the panel keeps its build (check the Wi-Fi)")
        print(f"  the panel keeps its build; trying again ({attempt + 1} of 3)")
        time.sleep(3)
    print(f"  written in {time.time() - t0:.0f} s ({len(image) / 1024 / (time.time() - t0):.0f} KB/s), the panel restarts")
    sent, now = time.time(), None
    while time.time() < sent + 150:  # the build confirms itself within 90 s of starting
        time.sleep(2)
        v = version(host)
        now = v or now
        if same(now) and now["confirmed"]:
            # confirmed without Home Assistant: the build answers over Wi-Fi, so the network is the suspect
            home = "" if now.get("home", True) else ", without Home Assistant (check the web settings' Diagnostics)"
            print(f"done: build {now['build']} runs on {now['partition']} and is confirmed{home}")
            return
        # the old build restarts 0.5 s after the upload, so answering later means the panel rolled back
        if v and not same(v) and time.time() - sent > 5:
            sys.exit("the panel went back to the previous build: the new one did not start well (see the log over USB)")
    if same(now):
        sys.exit("the new build runs but has not confirmed itself yet: check the panel")
    sys.exit("the panel did not come back in 150 s")


if __name__ == "__main__":
    main()
