#!/usr/bin/env python3
"""Fail when the tree holds private data: network addresses, home paths, or words from a private deny-list.

Usage: python3 tools/scrub_check.py [ROOT]

The deny-list is optional. Set SCRUB_DENYLIST to a file with one word per line (case-insensitive, "#" starts a
comment). Keep that file outside the repository. Exit code: 0 clean, 1 hits, 2 usage error.
"""
import ipaddress
import os
import pathlib
import re
import subprocess
import sys

SKIP_DIRS = {".git", ".pio", "managed_components", "node_modules", ".superpowers", ".claude",
             ".cache", "__pycache__"}
SKIP_PREFIX = ("firmware", "components")  # vendored third-party code
# Addresses that identify nobody: unspecified, loopback, public resolvers, the ESP32 access point default.
ALLOWED_IPS = {"0.0.0.0", "127.0.0.1", "1.1.1.1", "8.8.8.8", "8.8.4.4", "192.168.4.1"}
DOC_NET = ipaddress.ip_network("192.0.2.0/24")
ALLOWED_MACS = {"000000000000", "ffffffffffff"}
DOC_MAC_PREFIX = "00005e0053"  # RFC 7042 documentation range 00:00:5E:00:53:00-FF

IPV4 = re.compile(r"(?<![\d.])(?:\d{1,3}\.){3}\d{1,3}(?!\.?\d)")
MAC = re.compile(r"(?<![0-9A-Fa-f:-])(?:[0-9A-Fa-f]{2}([:-]))(?:[0-9A-Fa-f]{2}\1){4}[0-9A-Fa-f]{2}(?![0-9A-Fa-f:-])")
# Split so that this file does not match itself.
PATHS = re.compile("|".join(re.escape(p) for p in ("/Us" + "ers/", "/ho" + "me/", "~/" + "srv")))


def bad_ip(text):
    try:
        ip = ipaddress.ip_address(text)
    except ValueError:
        return False
    return not (text in ALLOWED_IPS or text.startswith("255.") or ip in DOC_NET)


def files(root):
    """Tracked and not-ignored files in a git checkout; every file otherwise."""
    try:
        out = subprocess.run(["git", "-C", str(root), "ls-files", "-z", "--cached", "--others", "--exclude-standard"],
                             capture_output=True, check=True).stdout
        names = sorted(pathlib.Path(n) for n in out.decode("utf-8", "surrogateescape").split("\0") if n)
    except (OSError, subprocess.CalledProcessError):
        names = sorted(p.relative_to(root) for p in root.rglob("*"))
    for rel in names:
        if not SKIP_DIRS.intersection(rel.parts) and rel.parts[:2] != SKIP_PREFIX and (root / rel).is_file():
            yield rel


def allowed_mac(hexmac):
    return hexmac in ALLOWED_MACS or hexmac.startswith(DOC_MAC_PREFIX)


def check(line, deny):
    hits = [f"IPv4 address {m.group()}" for m in IPV4.finditer(line) if bad_ip(m.group())]
    hits += [f"MAC address {m.group()}" for m in MAC.finditer(line)
             if not allowed_mac(re.sub("[:-]", "", m.group()).lower())]
    hits += [f"local path {m.group()}" for m in PATHS.finditer(line)]
    low = line.casefold()
    # Letter boundaries: "_" and digits separate words, "category" does not contain the word "cat".
    hits += [f"denied word '{w}'" for w in deny if re.search(rf"(?<![a-z]){re.escape(w)}(?![a-z])", low)]
    return hits


def main():
    if len(sys.argv) > 2:
        print(__doc__, file=sys.stderr)
        return 2
    root = pathlib.Path(sys.argv[1] if len(sys.argv) == 2 else pathlib.Path(__file__).parent.parent).resolve()
    if not root.is_dir():
        print(f"not a directory: {root}", file=sys.stderr)
        return 2
    deny = []
    deny_file = os.environ.get("SCRUB_DENYLIST")
    if deny_file:
        try:
            text = pathlib.Path(deny_file).read_text(encoding="utf-8")
        except OSError as e:
            print(f"cannot read SCRUB_DENYLIST: {e.strerror}", file=sys.stderr)
            return 2
        deny = [w.strip().casefold() for w in text.splitlines() if w.strip() and not w.lstrip().startswith("#")]
    count = 0
    for rel in files(root):
        for hit in check(str(rel), deny):
            print(f"{rel}:0: {hit} (file name)")
            count += 1
        data = (root / rel).read_bytes()
        if b"\0" in data[:8192]:
            continue
        for n, line in enumerate(data.decode("utf-8", "replace").splitlines(), 1):
            for hit in check(line, deny):
                print(f"{rel}:{n}: {hit}")
                count += 1
    print(f"scrub check: {count} hit(s), {len(deny)} denied word(s)")
    return 1 if count else 0


if __name__ == "__main__":
    sys.exit(main())
