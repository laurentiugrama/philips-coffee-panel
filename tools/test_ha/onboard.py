#!/usr/bin/env python3
"""Onboard the test HA: owner "admin", non-admin "coffee_panel", long-lived tokens.

Writes (mode 600, inside the test directory, never printed):
  token.txt        long-lived token of coffee_panel (give this one to the panel)
  admin_token.txt  long-lived token of admin (used by verify.py)
  admin_password.txt
"""
import asyncio
import secrets

from hactl import CLIENT_ID, DIR, aiohttp, request, save_secret, ws_call


async def access_token(session, code):
    reply = await request(session, "POST", "/auth/token", data={
        "grant_type": "authorization_code", "code": code, "client_id": CLIENT_ID})
    return reply["access_token"]


async def long_lived(session, token):
    return (await ws_call(session, token, {
        "type": "auth/long_lived_access_token", "client_name": "coffee-panel-test", "lifespan": 3650}))[0]


async def login(session, username, password):
    flow = await request(session, "POST", "/auth/login_flow", json={
        "client_id": CLIENT_ID, "handler": ["homeassistant", None], "redirect_uri": CLIENT_ID})
    step = await request(session, "POST", f"/auth/login_flow/{flow['flow_id']}", json={
        "client_id": CLIENT_ID, "username": username, "password": password})
    return await access_token(session, step["result"])


async def main():
    async with aiohttp.ClientSession() as session:
        steps = await request(session, "GET", "/api/onboarding")
        if any(s["step"] == "user" and s["done"] for s in steps):
            print("already onboarded")
            return
        password = secrets.token_urlsafe(18)
        reply = await request(session, "POST", "/api/onboarding/users", json={
            "client_id": CLIENT_ID, "name": "Admin", "username": "admin",
            "password": password, "language": "en"})
        save_secret("admin_password.txt", password)
        admin = await access_token(session, reply["auth_code"])
        await request(session, "POST", "/api/onboarding/core_config", admin)

        user = (await ws_call(session, admin, {
            "type": "config/auth/create", "name": "coffee_panel",
            "group_ids": ["system-users"]}))[0]["user"]
        panel_password = secrets.token_urlsafe(18)
        await ws_call(session, admin, {
            "type": "config/auth_provider/homeassistant/create", "user_id": user["id"],
            "username": "coffee_panel", "password": panel_password})

        save_secret("token.txt", await long_lived(session, await login(session, "coffee_panel", panel_password)))
        save_secret("admin_token.txt", await long_lived(session, admin))
    print(f"onboarded; tokens are in {DIR}")


asyncio.run(main())
