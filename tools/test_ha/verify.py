#!/usr/bin/env python3
"""End-to-end check of the package and blueprint on the running test HA.

Presses only the SIMULATED machine of sim_machine.yaml. Exits non-zero on failure.
"""
import asyncio
import sys
from datetime import datetime, timedelta, timezone

from hactl import aiohttp, read_secret, request, ws_call

STATUS = "sensor.philips_coffee_status"
DRINKS = ["espresso", "coffee", "americano", "cappuccino", "latte_macchiato", "hot_water"]
failures = []


def check(label, got, want):
    ok = got == want
    print(f"{'ok  ' if ok else 'FAIL'} {label}: {got!r}" + ("" if ok else f" (want {want!r})"))
    if not ok:
        failures.append(label)


class HA:
    def __init__(self, session, token):
        self.session, self.token = session, token

    async def state(self, entity):
        return (await request(self.session, "GET", f"/api/states/{entity}", self.token))["state"]

    async def number(self, entity):
        value = await self.state(entity)
        if value == "unknown" and entity.endswith(("_today", "_month")):
            return 0  # a utility meter has no state until its first drink
        return int(float(value))

    async def call(self, service, entity, **data):
        await request(self.session, "POST", "/api/services/" + service.replace(".", "/"),
                      self.token, json={"entity_id": entity, **data})

    async def press(self, button):
        await self.call("button.press", f"button.philips_coffee_{button}")

    async def wait_status(self, want, timeout=40):
        for _ in range(timeout * 5):
            if await self.state(STATUS) == want:
                return
            await asyncio.sleep(0.2)
        raise RuntimeError(f"status never became {want!r}")

    async def counts(self, drink):
        out = {}
        for name, entity in (("counter", f"counter.coffee_panel_{drink}_total"),
                             ("total", f"sensor.coffee_panel_{drink}_total"),
                             ("today", f"sensor.coffee_panel_{drink}_today"),
                             ("month", f"sensor.coffee_panel_{drink}_month"),
                             ("cups", "sensor.coffee_panel_cups_total")):
            out[name] = await self.number(entity)
        return out

    async def set_status(self, status):
        """Drive the simulated machine directly (states its buttons cannot reach)."""
        await self.call("input_select.select_option", "input_select.philips_coffee_status_sim",
                        option=status)
        await self.wait_status(status)

    async def brew(self, status, seconds=11):
        await self.set_status(status)
        await asyncio.sleep(seconds)


async def brewed(ha, label, drink, before, cups):
    await asyncio.sleep(2)  # automation, utility meters and templates settle
    after = await ha.counts(drink)
    for name in after:
        check(f"{label}: {name} +{cups}", after[name] - before[name], cups)


async def main():
    async with aiohttp.ClientSession() as session:
        admin = HA(session, read_secret("admin_token.txt"))
        panel = HA(session, read_secret("token.txt"))

        for drink in DRINKS:
            for entity in (f"counter.coffee_panel_{drink}_total", f"sensor.coffee_panel_{drink}_total",
                           f"sensor.coffee_panel_{drink}_today", f"sensor.coffee_panel_{drink}_month"):
                await admin.state(entity)  # raises if missing
        check("automation from blueprint is on",
              await admin.state("automation.coffee_panel_count_drinks"), "on")
        await admin.call("input_number.set_value", "input_number.philips_coffee_sim_brew_seconds", value=15)
        await admin.press("play_pause")  # ends a brew left over from an earlier run
        await asyncio.sleep(1)
        await admin.call("input_boolean.turn_off", "input_boolean.philips_coffee_sim_offline")
        await admin.set_status("Idle")

        before = await admin.counts("espresso")
        await admin.press("make_espresso")
        await admin.wait_status("Brewing Espresso")
        await admin.wait_status("Idle")
        await brewed(admin, "espresso", "espresso", before, 1)

        before = await admin.counts("espresso")
        await admin.press("select_espresso_2x")
        await admin.wait_status("2x Espresso selected")
        await admin.press("play_pause")
        await admin.wait_status("Brewing 2x Espresso")
        await admin.wait_status("Idle")
        await brewed(admin, "2x espresso", "espresso", before, 2)

        before = await admin.counts("espresso")
        await admin.press("make_espresso")
        await admin.wait_status("Brewing Espresso")
        await asyncio.sleep(4)
        await admin.press("play_pause")
        await admin.wait_status("Idle")
        await brewed(admin, "stopped before 10 s", "espresso", before, 0)

        before = await admin.counts("hot_water")
        await admin.press("select_hot_water")
        await admin.wait_status("Hot water selected")
        await admin.press("play_pause")
        await admin.wait_status("Making Hot Water")
        await admin.wait_status("Idle")
        await brewed(admin, "hot water", "hot_water", before, 1)

        before = await admin.counts("americano")
        await admin.brew("Brewing 2x Americano")
        await admin.set_status("Idle")
        await brewed(admin, "2x americano", "americano", before, 2)

        before = await admin.counts("coffee")
        await admin.brew("Brewing Coffee")
        await admin.call("input_boolean.turn_on", "input_boolean.philips_coffee_sim_offline")
        await admin.wait_status("unavailable")
        await brewed(admin, "exit to unavailable", "coffee", before, 0)
        await admin.call("input_boolean.turn_off", "input_boolean.philips_coffee_sim_offline")
        await admin.set_status("Idle")

        before = await admin.counts("coffee")
        await admin.brew("Brewing Coffee")
        await admin.set_status("Water empty")
        await brewed(admin, "coffee, then water empty", "coffee", before, 1)
        await admin.brew("Brewing Coffee")
        await admin.set_status("Idle")
        await brewed(admin, "resumed coffee counts once", "coffee", before, 1)

        before = await admin.counts("coffee")
        await admin.brew("Brewing Coffee")
        await admin.set_status("Idle")
        await brewed(admin, "next coffee after Idle", "coffee", before, 1)

        before = await admin.counts("coffee")
        await admin.brew("Brewing Coffee")
        await admin.set_status("Error")
        await asyncio.sleep(1)
        # pretend that count happened six minutes ago
        await admin.call("input_datetime.set_datetime", "input_datetime.coffee_panel_last_counted_at",
                         timestamp=datetime.now(timezone.utc).timestamp() - 360)
        await admin.brew("Brewing Coffee")
        await admin.set_status("Idle")
        await brewed(admin, "same coffee 6 minutes later", "coffee", before, 2)

        # What the panel does with its non-admin token.
        await panel.call("input_datetime.set_datetime", "input_datetime.coffee_panel_grease_last",
                         datetime="2026-01-02 03:04:05")
        check("panel user sets maintenance date",
              await panel.state("input_datetime.coffee_panel_grease_last"), "2026-01-02 03:04:05")
        await panel.call("input_number.set_value", "input_number.coffee_panel_grease_cups", value=3)
        check("panel user sets maintenance cups",
              await panel.number("input_number.coffee_panel_grease_cups"), 3)

        ids = [f"sensor.coffee_panel_{d}_total" for d in DRINKS]
        start = (datetime.now(timezone.utc) - timedelta(days=7)).isoformat()
        metadata, _ = await ws_call(
            session, panel.token,
            {"type": "recorder/list_statistic_ids", "statistic_type": "sum"},
            {"type": "recorder/statistics_during_period", "start_time": start,
             "statistic_ids": ids, "period": "day", "types": ["change"]})
        have = {m["statistic_id"] for m in metadata}
        check("long-term statistics for every drink total", sorted(set(ids) - have), [])

    print("FAILED: " + ", ".join(failures) if failures else "all checks passed")
    return 1 if failures else 0


sys.exit(asyncio.run(main()))
