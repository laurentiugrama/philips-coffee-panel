#!/usr/bin/env python3
"""The panel's Home Assistant logic, built for the host (test/host/ha_bridge.c), against the running test HA.

Usage: tools/test_ha/bridge.sh   (builds test/host/ha_bridge.c and runs this with it)

The bridge holds the websocket with the panel's non-admin token (token.txt) and passes messages to and from the C
program, which runs the firmware's discovery, subscription, commands and parsing. It checks that discovery finds the
SIMULATED machine of sim_machine.yaml, that a drink sent by the panel brews there and counts in the package counters,
and that the 7-day chart loads. The admin token only resets the simulator. Exits non-zero on failure.
"""
import asyncio
import json
import sys
import time

from hactl import URL, aiohttp, read_secret, request

RC_ESPRESSO, RC_ESPRESSO_2X = 0, 1
DR_ESPRESSO = 0
CMD_DRINK, CMD_FETCH_CHART = 0, 4
failures = []


def check(label, ok, detail=""):
    print(("ok   " if ok else "FAIL ") + label + (f": {detail}" if detail else ""))
    if not ok:
        failures.append(label)


async def main(binary):
    token, admin = read_secret("token.txt"), read_secret("admin_token.txt")
    proc = await asyncio.create_subprocess_exec(binary, stdin=asyncio.subprocess.PIPE, stdout=asyncio.subprocess.PIPE)
    answers = asyncio.Queue()
    async with aiohttp.ClientSession() as session:
        # the simulator: Idle, brews of 12 s (the counting rule needs 10)
        await request(session, "POST", "/api/services/input_number/set_value", admin,
                      json={"entity_id": "input_number.philips_coffee_sim_brew_seconds", "value": 12})
        await request(session, "POST", "/api/services/input_boolean/turn_off", admin,
                      json={"entity_id": "input_boolean.philips_coffee_sim_offline"})
        await request(session, "POST", "/api/services/input_select/select_option", admin,
                      json={"entity_id": "input_select.philips_coffee_status_sim", "option": "Idle"})
        ws = await session.ws_connect(URL + "/api/websocket", max_msg_size=0)

        def to_panel(obj):
            proc.stdin.write((json.dumps(obj) + "\n").encode())

        async def from_ha():
            async for msg in ws:
                m = json.loads(msg.data)
                if m.get("type") == "auth_required":
                    await ws.send_json({"type": "auth", "access_token": token})
                elif m.get("type") == "auth_invalid":
                    check("auth with the non-admin token", False)
                    return
                else:
                    if m.get("type") == "result" and not m.get("success"):
                        print(f"     HA refused call {m.get('id')}: {m.get('error')}")
                    to_panel(m)

        async def from_panel():
            while line := await proc.stdout.readline():
                text = line.decode().strip()
                if not text.startswith("{"):
                    print("     panel:", text)
                    continue
                m = json.loads(text)
                if "panel" in m:
                    await answers.put(m["panel"])
                else:
                    if m.get("type") != "subscribe_entities":
                        print("     panel -> HA:", text[:160])
                    await ws.send_json(m)

        async def ticks():
            while True:
                await asyncio.sleep(1)
                to_panel({"type": "tick", "ms": int(time.monotonic() * 1000)})

        async def ask(obj):
            to_panel(obj)
            return await asyncio.wait_for(answers.get(), 10)

        async def wait_status(want, timeout=40):
            end = time.monotonic() + timeout
            while time.monotonic() < end:
                d = await ask({"type": "dump"})
                if d["status"] == want:
                    return d
                await asyncio.sleep(0.3)
            check(f"status {want!r}", False, d["status"])
            return d

        tasks = [asyncio.create_task(t()) for t in (from_ha, from_panel, ticks)]
        await asyncio.sleep(4)  # auth_ok goes to the panel, which asks the registry, then subscribes
        d = await ask({"type": "dump"})
        check("discovery: prefix of the simulated machine", d["prefix"] == "philips_coffee", d["prefix"])
        check("subscribed, snapshot in", d["link_up"] and d["snapshot"])
        check("package found: counts and charts from HA", d["has_history"] and not d["local_store"])
        check("espresso, 2x espresso, coffee, cappuccino available",
              all(d["rc_avail"][i] for i in (0, 1, 2, 5)), str(d["rc_avail"]))
        check("power and Play/Pause found", d["can_power"] and d["can_stop"])
        roles = {r["key"]: r["current"] for r in d["discovery"]["roles"]}
        check("discovery JSON: status role", roles.get("status") == "sensor.philips_coffee_status", str(roles.get("status")))
        check("discovery JSON: the machine's entities listed", len(d["discovery"]["entities"]) >= 10,
              str(len(d["discovery"]["entities"])))
        print("     rc_avail", d["rc_avail"], "entities", len(d["discovery"]["entities"]))

        # a drink from the panel, on the simulated machine
        before = d["total"][DR_ESPRESSO]
        a = await ask({"type": "cmd", "cmd": CMD_DRINK, "arg": RC_ESPRESSO})
        check("espresso sent", a["sent"])
        await wait_status("Brewing Espresso")
        await wait_status("Idle")
        await asyncio.sleep(3)  # automation, counter, utility meters
        d = await ask({"type": "dump"})
        check("espresso counted in counter.coffee_panel_espresso_total", d["total"][DR_ESPRESSO] == before + 1,
              f"{before} -> {d['total'][DR_ESPRESSO]}")

        # 2x espresso: select, then Play/Pause once the machine shows it
        before = d["total"][DR_ESPRESSO]
        a = await ask({"type": "cmd", "cmd": CMD_DRINK, "arg": RC_ESPRESSO_2X})
        check("2x espresso sent", a["sent"])
        await wait_status("Brewing 2x Espresso")
        await wait_status("Idle")
        await asyncio.sleep(3)
        d = await ask({"type": "dump"})
        check("2x espresso counted as 2 cups", d["total"][DR_ESPRESSO] == before + 2, f"{before} -> {d['total'][DR_ESPRESSO]}")
        check("not busy after the drink", not d["busy"])

        # the 7-day chart from HA's statistics; the last bar is today's live count
        a = await ask({"type": "cmd", "cmd": CMD_FETCH_CHART, "arg": 0})
        check("7-day chart requested", a["sent"])
        await asyncio.sleep(2)
        d = await ask({"type": "dump"})
        check("7-day chart loaded", d["chart7_valid"] and len(d["chart7"]) == 7, str(d["chart7"]))
        check("today's bar = today's count", d["chart7"] and d["chart7"][-1] == sum(d["today"]),
              f"{d['chart7']} today {d['today']}")
        for t in tasks:
            t.cancel()
        await ws.close()
    proc.stdin.close()
    await proc.wait()
    print("panel_bridge:", "FAILED " + ", ".join(failures) if failures else "all checks passed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(asyncio.run(main(sys.argv[1])))
