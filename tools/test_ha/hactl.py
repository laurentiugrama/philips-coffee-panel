"""Small helpers shared by onboard.py and verify.py (run with the test venv's Python)."""
import asyncio
import os
import tempfile
from pathlib import Path

import aiohttp

URL = "http://127.0.0.1:8124"
CLIENT_ID = URL + "/"
DIR = Path(os.environ.get("TEST_HA_DIR") or Path(tempfile.gettempdir()) / "coffee_panel_test_ha")


def save_secret(name, value):
    path = DIR / name
    path.unlink(missing_ok=True)
    with os.fdopen(os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600), "w") as f:
        f.write(value)


def read_secret(name):
    return (DIR / name).read_text().strip()


async def ws_call(session, token, *messages):
    """Send commands over one websocket; return their results. Errors raise."""
    async with session.ws_connect(URL + "/api/websocket") as ws:
        await ws.receive_json()  # auth_required
        await ws.send_json({"type": "auth", "access_token": token})
        if (await ws.receive_json())["type"] != "auth_ok":
            raise RuntimeError("websocket authentication failed")
        results = []
        for i, msg in enumerate(messages, 1):
            await ws.send_json({"id": i, **msg})
            reply = await asyncio.wait_for(ws.receive_json(), 30)
            if not reply.get("success"):
                raise RuntimeError(f"{msg['type']}: {reply.get('error')}")
            results.append(reply.get("result"))
        return results


async def request(session, method, path, token=None, **kwargs):
    headers = {"Authorization": f"Bearer {token}"} if token else {}
    async with session.request(method, URL + path, headers=headers, **kwargs) as r:
        if r.status >= 400:
            raise RuntimeError(f"{method} {path}: HTTP {r.status}")
        return await r.json()


__all__ = ["aiohttp", "CLIENT_ID", "DIR", "save_secret", "read_secret", "ws_call", "request"]
