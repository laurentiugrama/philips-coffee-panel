#!/usr/bin/env python3
"""A fake ESPHome coffee machine speaking the ESPHome native API.

It exposes the entities of the Philips coffee machine ESPHome component, with the
component's default object ids, and simulates a machine:

  make_<drink>            -> "Brewing <Drink>" for --brew-seconds, then "Idle"
  select_<drink>          -> "<Drink> selected"; then play_pause -> "Brewing <Drink>"
  play_pause while brewing -> "Idle" (Stop)
  power on                -> "Preparing" for --transition-seconds, then "Idle"
  power off               -> "Cleaning" for --transition-seconds, then "Off"

Plaintext by default; with --key (base64, 32 bytes) it speaks Noise
(Noise_NNpsk0_25519_ChaChaPoly_SHA256) like an ESPHome device with `api: encryption: key:`.

Needs `aioesphomeapi` (for api_pb2) and `noiseprotocol`:

    python3 -m venv .venv && .venv/bin/pip install aioesphomeapi noiseprotocol
    .venv/bin/python tools/fake_esphome/server.py --port 6053 --key "$(openssl rand -base64 32)"

With --port 0 it picks a free port. Either way it prints `LISTENING <port>` once ready.
"""
from __future__ import annotations

import argparse
import asyncio
import base64
import binascii
import sys
import time

from aioesphomeapi import api_pb2 as pb
from aioesphomeapi.api_options_pb2 import id as msg_id_ext
from aioesphomeapi.object_id import compute_object_id
from noise.connection import NoiseConnection

NOISE_NAME = b"Noise_NNpsk0_25519_ChaChaPoly_SHA256"
PROLOGUE = b"NoiseAPIInit\x00\x00"
DEVICE_NAME = "coffee-machine"
DEVICE_MAC = "00:00:5E:00:53:01"  # RFC 7042 documentation address, not a real device

# Recipe key -> the name the machine shows in its status ("Brewing <name>", "<name> selected").
# Hot water says "Making Hot Water" (the component's state_hot_water_brewing).
RECIPES = {
    "espresso": "Espresso",
    "espresso_2x": "2x Espresso",
    "coffee": "Coffee",
    "coffee_2x": "2x Coffee",
    "americano": "Americano",
    "cappuccino": "Cappuccino",
    "latte_macchiato": "Latte Macchiato",
    "hot_water": "Hot Water",
}

MSG_ID = {}
MSG_CLASS = {}
for _name in dir(pb):
    _cls = getattr(pb, _name)
    if isinstance(_cls, type) and hasattr(_cls, "DESCRIPTOR") and hasattr(_cls.DESCRIPTOR, "fields"):
        _opts = _cls.DESCRIPTOR.GetOptions()
        if _opts.HasExtension(msg_id_ext):
            MSG_ID[_cls] = _opts.Extensions[msg_id_ext]
            MSG_CLASS[_opts.Extensions[msg_id_ext]] = _cls


def log(*args):
    print(f"[fake_esphome {time.strftime('%H:%M:%S')}]", *args, file=sys.stderr, flush=True)


def varint(v: int) -> bytes:
    out = bytearray()
    while True:
        b = v & 0x7F
        v >>= 7
        out.append(b | (0x80 if v else 0))
        if not v:
            return bytes(out)


async def read_varint(reader: asyncio.StreamReader) -> int:
    shift = result = 0
    while True:
        b = (await reader.readexactly(1))[0]
        result |= (b & 0x7F) << shift
        if not b & 0x80:
            return result
        shift += 7
        if shift > 63:
            raise ValueError("bad varint")


class Entity:
    def __init__(self, kind, object_id, name, key):
        self.kind, self.object_id, self.name, self.key = kind, object_id, name, key


class Machine:
    """The simulated machine, shared by every connection."""

    def __init__(self, args):
        self.args = args
        self.entities: list[Entity] = []
        key = 0x1000

        def add(kind, object_id, name):
            nonlocal key
            key += 1
            # ESPHome derives the object id from the name; keep the two consistent.
            assert compute_object_id(name) == object_id, (name, object_id)
            e = Entity(kind, object_id, name, key)
            self.entities.append(e)
            return e

        self.status = add("text_sensor", "status", "Status")
        self.power = add("switch", "power", "Power")
        self.play_pause = add("button", "play_pause", "Play/Pause")
        skip = set(args.without or [])
        for rk, rn in RECIPES.items():
            if rk in skip:
                continue
            title = rk.replace("_", " ").title()  # "Espresso 2X" -> object id "espresso_2x"
            add("button", f"make_{rk}", f"Make {title}")
            add("button", f"select_{rk}", f"Select {title}")
        self.by_key = {e.key: e for e in self.entities}
        self.status_text = "Off" if args.start_off else "Idle"
        self.power_on = not args.start_off
        self.brewing: str | None = None
        self.timer: asyncio.TimerHandle | None = None
        self.subscribers: set[Connection] = set()

    # ---- state ----
    def set_status(self, text):
        self.status_text = text
        log(f"status = {text!r}")
        for c in list(self.subscribers):
            c.send_state(self.status)

    def set_power(self, on):
        self.power_on = on
        for c in list(self.subscribers):
            c.send_state(self.power)

    def _later(self, seconds, fn):
        if self.timer:
            self.timer.cancel()
        self.timer = asyncio.get_running_loop().call_later(seconds, fn)

    def _cancel(self):
        if self.timer:
            self.timer.cancel()
            self.timer = None

    def _brew(self, rk):
        self.brewing = rk
        self.set_status(f"Making {RECIPES[rk]}" if rk == "hot_water" else f"Brewing {RECIPES[rk]}")

        def finish():
            self.brewing = None
            self.timer = None
            self.set_status("Idle")

        self._later(self.args.brew_seconds, finish)

    # ---- commands ----
    def press(self, e: Entity):
        log(f"button {e.object_id}")
        oid = e.object_id
        if oid == "play_pause":
            if self.status_text.startswith(("Brewing ", "Making ")):
                self._cancel()
                self.brewing = None
                self.set_status("Idle")
            elif self.status_text.endswith(" selected"):
                rk = next(k for k, n in RECIPES.items() if f"{n} selected" == self.status_text)
                self._brew(rk)
            else:
                log("play_pause ignored: nothing selected")
            return
        if self.status_text != "Idle":
            log(f"{oid} ignored: machine is {self.status_text!r}")
            return
        if oid.startswith("make_"):
            self._brew(oid[5:])
        elif oid.startswith("select_"):
            self.set_status(f"{RECIPES[oid[7:]]} selected")

    def switch(self, e: Entity, on: bool):
        log(f"switch {e.object_id} -> {'on' if on else 'off'}")
        if e is not self.power or on == self.power_on:
            return
        self._cancel()
        self.brewing = None
        self.set_power(on)
        t = self.args.transition_seconds
        if on:
            self.set_status("Preparing")
            self._later(t, lambda: self.set_status("Idle"))
        else:
            self.set_status("Cleaning")
            self._later(t, lambda: self.set_status("Off"))


class Connection:
    def __init__(self, machine: Machine, reader, writer, psk: bytes | None):
        self.m = machine
        self.reader, self.writer = reader, writer
        self.psk = psk
        self.noise: NoiseConnection | None = None
        self.peer = writer.get_extra_info("peername")
        self.last_pong = time.monotonic()
        self.closed = False

    # ---- framing ----
    def send(self, msg):
        if self.closed:
            return
        mid = MSG_ID[type(msg)]
        data = msg.SerializeToString()
        if self.noise:
            plain = bytes([mid >> 8, mid & 0xFF, len(data) >> 8, len(data) & 0xFF]) + data
            ct = self.noise.encrypt(plain)
            self.writer.write(bytes([0x01, len(ct) >> 8, len(ct) & 0xFF]) + ct)
        else:
            self.writer.write(b"\x00" + varint(len(data)) + varint(mid) + data)

    async def read_noise_frame(self) -> bytes:
        hdr = await self.reader.readexactly(3)
        if hdr[0] != 0x01:
            # Like an encrypted ESPHome device: an explicit handshake reject, then close.
            self.write_noise_frame(b"\x01Bad indicator byte")
            await self.writer.drain()
            raise ValueError(f"bad noise preamble {hdr[0]} (client without a key?)")
        return await self.reader.readexactly((hdr[1] << 8) | hdr[2])

    def write_noise_frame(self, payload: bytes):
        self.writer.write(bytes([0x01, len(payload) >> 8, len(payload) & 0xFF]) + payload)

    async def read_message(self):
        if self.noise:
            frame = await self.read_noise_frame()
            plain = self.noise.decrypt(frame)
            return (plain[0] << 8) | plain[1], plain[4:]
        pre = (await self.reader.readexactly(1))[0]
        if pre != 0x00:
            # Like a plaintext ESPHome device: answer with a 0x00-framed message, then close.
            self.writer.write(b"\x00")
            await self.writer.drain()
            raise ValueError(f"bad plaintext preamble {pre} (client tried encryption?)")
        length = await read_varint(self.reader)
        mid = await read_varint(self.reader)
        return mid, await self.reader.readexactly(length)

    async def handshake(self):
        hello = await self.read_noise_frame()  # the empty client hello
        if hello:
            log("client hello not empty, ignoring its content")
        self.write_noise_frame(b"\x01" + DEVICE_NAME.encode() + b"\x00" + DEVICE_MAC.encode() + b"\x00")
        frame = await self.read_noise_frame()
        if not frame or frame[0] != 0x00:
            raise ValueError("bad handshake frame")
        proto = NoiseConnection.from_name(NOISE_NAME)
        proto.set_as_responder()
        proto.set_psks(self.psk)
        proto.set_prologue(PROLOGUE)
        proto.start_handshake()
        try:
            proto.read_message(frame[1:])
        except Exception:  # noqa: BLE001 - wrong key or tampered message
            self.write_noise_frame(b"\x01Handshake MAC failure")
            await self.writer.drain()
            raise ValueError("handshake MAC failure (wrong key?)") from None
        self.write_noise_frame(b"\x00" + proto.write_message())
        self.noise = proto
        log(f"{self.peer}: noise handshake done")

    # ---- entities and states ----
    def send_state(self, e: Entity):
        if e.kind == "text_sensor":
            self.send(pb.TextSensorStateResponse(key=e.key, state=self.m.status_text))
        elif e.kind == "switch":
            self.send(pb.SwitchStateResponse(key=e.key, state=self.m.power_on))

    def list_entities(self):
        oid = (lambda e: "") if self.m.args.no_object_id else (lambda e: e.object_id)
        for e in self.m.entities:
            if e.kind == "button":
                self.send(pb.ListEntitiesButtonResponse(object_id=oid(e), key=e.key, name=e.name, icon="mdi:coffee"))
            elif e.kind == "switch":
                self.send(pb.ListEntitiesSwitchResponse(object_id=oid(e), key=e.key, name=e.name))
            elif e.kind == "text_sensor":
                self.send(pb.ListEntitiesTextSensorResponse(object_id=oid(e), key=e.key, name=e.name))
            if e is self.m.status and self.m.args.big_entity:
                # A select with many options: one message over the panel's 1 KB frame limit.
                self.send(pb.ListEntitiesSelectResponse(object_id="grinder_setting", key=0x0FFF,
                                                        name="Grinder Setting",
                                                        options=[f"option number {i}" for i in range(80)]))
        self.send(pb.ListEntitiesDoneResponse())

    async def pinger(self):
        n = self.m.args.ping_seconds
        while not self.closed:
            await asyncio.sleep(n)
            if time.monotonic() - self.last_pong > 3 * n:
                log(f"{self.peer}: no ping response, closing")
                self.writer.close()
                return
            self.send(pb.PingRequest())
            await self.writer.drain()

    async def run(self):
        ping_task = None
        try:
            if self.psk:
                await self.handshake()
            while True:
                mid, data = await self.read_message()
                cls = MSG_CLASS.get(mid)
                msg = cls.FromString(data) if cls else None
                if mid == 1:
                    log(f"{self.peer}: hello from {msg.client_info!r} api {msg.api_version_major}.{msg.api_version_minor}")
                    self.send(pb.HelloResponse(api_version_major=1, api_version_minor=14,
                                               server_info="fake_esphome 2026.1.0", name=DEVICE_NAME))
                    if self.m.args.ping_seconds:
                        ping_task = asyncio.create_task(self.pinger())
                elif mid == 3:
                    if self.m.args.legacy_auth:
                        self.send(pb.AuthenticationResponse(invalid_password=False))
                elif mid == 5:
                    self.send(pb.DisconnectResponse())
                    await self.writer.drain()
                    log(f"{self.peer}: client disconnected")
                    return
                elif mid == 7:
                    self.send(pb.PingResponse())
                elif mid == 8:
                    self.last_pong = time.monotonic()
                    log(f"{self.peer}: ping answered")
                elif mid == 9:
                    self.send(pb.DeviceInfoResponse(name=DEVICE_NAME, mac_address=DEVICE_MAC,
                                                    esphome_version="2026.1.0", model="fake",
                                                    friendly_name="Coffee machine",
                                                    api_encryption_supported=True))
                elif mid == 11:
                    self.list_entities()
                elif mid == 20:
                    self.m.subscribers.add(self)
                    self.send_state(self.m.status)
                    self.send_state(self.m.power)
                    if self.m.args.ask_time:
                        self.send(pb.GetTimeRequest())
                elif mid == 37:
                    log(f"{self.peer}: time from client {msg.epoch_seconds}")
                elif mid == 62:
                    e = self.m.by_key.get(msg.key)
                    if e and e.kind == "button":
                        self.m.press(e)
                    else:
                        log(f"button command for unknown key {msg.key:#x}")
                elif mid == 33:
                    e = self.m.by_key.get(msg.key)
                    if e and e.kind == "switch":
                        self.m.switch(e, msg.state)
                    else:
                        log(f"switch command for unknown key {msg.key:#x}")
                else:
                    log(f"{self.peer}: ignoring message {mid}")
                await self.writer.drain()
        except (asyncio.IncompleteReadError, ConnectionError):
            log(f"{self.peer}: connection closed")
        except ValueError as err:
            log(f"{self.peer}: {err}")
        finally:
            self.closed = True
            self.m.subscribers.discard(self)
            if ping_task:
                ping_task.cancel()
            self.writer.close()


async def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--host", default="0.0.0.0")
    ap.add_argument("--port", type=int, default=6053, help="0 picks a free port")
    ap.add_argument("--key", help="base64 API encryption key (32 bytes); none = plaintext")
    ap.add_argument("--brew-seconds", type=float, default=15)
    ap.add_argument("--transition-seconds", type=float, default=3)
    ap.add_argument("--start-off", action="store_true", help="start with the machine off")
    ap.add_argument("--ping-seconds", type=float, default=0, help="send PingRequest this often (0: never)")
    ap.add_argument("--no-object-id", action="store_true", help="leave object_id empty, as newer ESPHome may")
    ap.add_argument("--legacy-auth", action="store_true", help="answer AuthenticationRequest, as old ESPHome did")
    ap.add_argument("--ask-time", action="store_true", help="send GetTimeRequest after subscribe")
    ap.add_argument("--big-entity", action="store_true", help="also list a select entity larger than 1 KB")
    ap.add_argument("--without", action="append", help="leave out a recipe's buttons, e.g. --without latte_macchiato")
    args = ap.parse_args()
    psk = None
    if args.key:
        try:
            psk = base64.b64decode(args.key, validate=True)
        except binascii.Error:
            ap.error("--key is not base64")
        if len(psk) != 32:
            ap.error("--key must decode to 32 bytes")
    machine = Machine(args)

    async def on_client(reader, writer):
        log(f"{writer.get_extra_info('peername')}: connected")
        await Connection(machine, reader, writer, psk).run()

    server = await asyncio.start_server(on_client, args.host, args.port)
    port = server.sockets[0].getsockname()[1]
    log(f"{'noise' if psk else 'plaintext'} API on port {port}, {len(machine.entities)} entities")
    print(f"LISTENING {port}", flush=True)
    async with server:
        await server.serve_forever()


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        pass
