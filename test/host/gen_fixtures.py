#!/usr/bin/env python3
"""Writes the synthetic Home Assistant fixtures of the host tests (no captured data).

subscribe_snapshot.json / subscribe_change.json: subscribe_entities messages ("a" full state, "c" diff) for the
machine's status sensor (default id) and the coffee_panel package. stats_7d.json / stats_dst.json:
recorder/statistics_during_period results ("change" per day) for the package's total sensors.
Run from the repository root: python3 test/host/gen_fixtures.py
"""
import json
import os

HERE = os.path.dirname(os.path.abspath(__file__))
DRINKS = ["espresso", "coffee", "americano", "cappuccino", "latte_macchiato", "hot_water"]
LC = 1797402559.5  # 2026-12-17 local time


def write(name, obj):
    with open(os.path.join(HERE, name), "w") as f:
        json.dump(obj, f, indent=1, sort_keys=True)
        f.write("\n")


def ent(state, attrs=None, lc=LC):
    return {"s": state, "a": attrs or {}, "lc": lc}


def dt(ts, year, name):
    return ent("synthetic", {"friendly_name": name, "has_date": True, "has_time": True, "timestamp": ts, "year": year})


def snapshot():
    month = {"espresso": "49", "coffee": "22", "americano": "3", "cappuccino": "25",
             "latte_macchiato": "unknown", "hot_water": "0"}
    a = {"sensor.coffee_machine_status": ent("Off", {"friendly_name": "Coffee machine Status"}, 1797402000.0)}
    for d in DRINKS:
        a[f"sensor.coffee_panel_{d}_today"] = ent("0" if d != "latte_macchiato" else "unknown",
                                                  {"state_class": "total_increasing"})
        a[f"sensor.coffee_panel_{d}_month"] = ent(month[d], {"state_class": "total_increasing"})
        total = month[d] if month[d] != "unknown" else "0"
        a[f"counter.coffee_panel_{d}_total"] = ent(total, {"step": 1}, 1797300000.0 if total != "0" else LC)
    a["sensor.coffee_panel_cups_total"] = ent("99.0", {"state_class": "total_increasing"})
    a["input_datetime.coffee_panel_grease_last"] = dt(1796421600.0, 2026, "Grease last")
    a["input_datetime.coffee_panel_aquaclean_last"] = dt(1796421600.0, 2026, "AquaClean last")
    a["input_datetime.coffee_panel_descale_last"] = dt(1797333993.0, 2026, "Descale last")
    a["input_number.coffee_panel_grease_cups"] = ent("73.0", {"min": 0, "max": 100000, "step": 1})
    a["input_number.coffee_panel_aquaclean_cups"] = ent("0.0", {"min": 0, "max": 100000, "step": 1})
    a["sensor.unrelated_temperature"] = ent("21.5")
    write("subscribe_snapshot.json", {"a": a})
    write("subscribe_change.json",
          {"c": {"sensor.coffee_machine_status": {"+": {"s": "Brewing Coffee", "lc": 1797608033.624625}}}})


def stats(name, day0_ms, rows):
    """rows: {drink: [change per day]}, one row every 24 h from day0_ms."""
    out = {}
    for d, changes in rows.items():
        out[f"sensor.coffee_panel_{d}_total"] = [
            {"start": day0_ms + i * 86400000, "end": day0_ms + (i + 1) * 86400000, "change": float(c)}
            for i, c in enumerate(changes)]
    write(name, out)


def main():
    snapshot()
    # six days of rows before the live day
    stats("stats_7d.json", 1797112800000, {
        "espresso": [6, 5, 0, 4, 2, 2], "coffee": [2, 0, 2, 1, 4, 1], "americano": [0, 1, 0, 0, 1, 0],
        "cappuccino": [1, 1, 2, 2, 2, 5], "latte_macchiato": [0, 0, 0, 1, 0, 0], "hot_water": [0, 0, 0, 0, 0, 0]})
    # around the end of DST (2026-10-25): starts are local midnights, so the day after the change is 25 h later
    starts = [1792530000000, 1792616400000, 1792702800000, 1792789200000, 1792965600000, 1793052000000]
    rows = {"espresso": [3, 4, 2, 3, 1, 6], "coffee": [1, 2, 3, 1, 2, 1], "cappuccino": [0, 1, 1, 0, 1, 2],
            "hot_water": [0, 0, 0, 1, 0, 0], "americano": [0, 0, 1, 0, 0, 0], "latte_macchiato": [0, 0, 0, 0, 2, 0]}
    out = {}
    for d, ch in rows.items():
        out[f"sensor.coffee_panel_{d}_total"] = [{"start": s, "end": s + 86400000, "change": c} for s, c in zip(starts, ch)]
    write("stats_dst.json", out)


if __name__ == "__main__":
    main()
