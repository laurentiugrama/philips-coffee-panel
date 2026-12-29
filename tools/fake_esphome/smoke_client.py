#!/usr/bin/env python3
"""Checks tools/fake_esphome/server.py with the real aioesphomeapi client:
connects, lists the entities, presses make_espresso and waits for Brewing -> Idle.

    python3 tools/fake_esphome/smoke_client.py --port 6053 [--key BASE64]
"""
import argparse
import asyncio
import sys

from aioesphomeapi import APIClient, ButtonInfo, TextSensorState


async def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=6053)
    ap.add_argument("--key")
    ap.add_argument("--timeout", type=float, default=10)
    a = ap.parse_args()
    cli = APIClient(a.host, a.port, None, noise_psk=a.key, client_info="smoke")
    await cli.connect(login=True)
    info = await cli.device_info()
    entities, _ = await cli.list_entities_services()
    by_oid = {e.object_id: e for e in entities}
    print(f"device {info.name}: {len(entities)} entities")
    seen = []
    changed = asyncio.Event()

    def on_state(s):
        if isinstance(s, TextSensorState) and s.key == by_oid["status"].key:
            seen.append(s.state)
            changed.set()

    cli.subscribe_states(on_state)
    await asyncio.sleep(0.3)
    assert isinstance(by_oid["make_espresso"], ButtonInfo)
    cli.button_command(by_oid["make_espresso"].key)
    deadline = asyncio.get_running_loop().time() + a.timeout
    while "Idle" not in seen[seen.index("Brewing Espresso") + 1:] if "Brewing Espresso" in seen else True:
        changed.clear()
        await asyncio.wait_for(changed.wait(), max(0.1, deadline - asyncio.get_running_loop().time()))
    print("states:", seen)
    await cli.disconnect()


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except Exception as err:  # noqa: BLE001
        print("smoke FAILED:", repr(err), file=sys.stderr)
        sys.exit(1)
