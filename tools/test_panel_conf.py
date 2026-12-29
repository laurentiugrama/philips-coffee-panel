#!/usr/bin/env python3
"""Host test of tools/panel_conf.py: CONTROLS fails closed, values become C strings. Run by tools/test_host.sh."""
import importlib.util, pathlib, sys

spec = importlib.util.spec_from_file_location("panel_conf", pathlib.Path(__file__).with_name("panel_conf.py"))
pc = importlib.util.module_from_spec(spec)
spec.loader.exec_module(pc)

checks = fails = 0


def check(cond, what):
    global checks, fails
    checks += 1
    if not cond:
        fails += 1
        print(f"test_panel_conf: FAILED {what}", file=sys.stderr)


def controls(text):
    return pc.controls_define(pc.parse(text)[1])


check(controls("") == (None, None), "no CONTROLS: firmware default")
check(controls("CONTROLS=\n") == (None, None), "empty: firmware default")
check(controls("# CONTROLS=1\n") == (None, None), "commented out")
check(controls("CONTROLS=1\n") == ("1", None), "1")
check(controls("CONTROLS=0\n") == ("0", None), "0")
check(controls("  CONTROLS = 0  \n") == ("0", None), "spaces")
for bad in ("off", '"0"', "0 # comment", "no", "1 # on", "true", "01"):
    d, w = controls(f"CONTROLS={bad}\n")
    check(d == "0" and w and "LOCKED" in w, f"invalid {bad!r} locks")
check(controls("CONTROLS=1\nCONTROLS=0\n")[0] == "0", "any 0 locks")
check(controls("CONTROLS=0\nCONTROLS=1\n")[0] == "0", "a later 1 does not unlock")
check(controls("CONTROLS=1\nCONTROLS=x\n")[0] == "0", "a later invalid value locks")
check(controls("controls=0\n") == ("0", None), "lower-case key locks")
check(controls("Controls=1\n") == ("1", None), "mixed-case key")
check(controls("controls=OFF\n")[0] == "0", "lower-case key, invalid value locks")
check(pc.parse("Wifi_Ssid=x\nOTA_HOST=h\nTYPO=1\n")[0]["WIFI_SSID"] == "x", "keys fold case")
check(pc.parse("Wifi_Ssid=x\nOTA_HOST=h\nTYPO=1\n")[2] == ["TYPO"], "unknown keys reported, tool keys not")

values, _, _ = pc.parse("HA_TOKEN=a\"b\\c\nTZ=EET-2EEST,M3.5.0/3,M10.5.0/4\nUNKNOWN=1\n")
h = pc.header_text(values, "0")
check('#define PANEL_HA_TOKEN "a\\x22b\\x5Cc"' in h, "quote and backslash escaped")
check('#define PANEL_TZ "EET-2EEST,M3.5.0/3,M10.5.0/4"' in h, "TZ")
check("#define PANEL_CONTROLS_DEFAULT 0\n" in h, "lock define")
check("UNKNOWN" not in h, "unknown key dropped")
check("PANEL_CONTROLS_DEFAULT" not in pc.header_text(values, None), "no define without CONTROLS")

print(f"test_panel_conf: {checks} checks, {fails} failed")
sys.exit(1 if fails else 0)
