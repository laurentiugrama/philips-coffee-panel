#!/usr/bin/env python3
"""Generates protobuf fixtures for test/host/test_pb_roundtrip.c from aioesphomeapi's api_pb2.

    python3 tools/fake_esphome/gen_pb_fixtures.py > test/host/esphome_pb_fixtures.txt

Each line: `name message_id hex [expected values...]`.
"""
import struct

from aioesphomeapi import api_pb2 as pb
from aioesphomeapi.object_id import compute_object_id


def line(name, msg, *extra):
    msg_id = msg.DESCRIPTOR.GetOptions().Extensions[__import__("aioesphomeapi.api_options_pb2").api_options_pb2.id]
    data = msg.SerializeToString()
    print(name, msg_id, data.hex() or "-", *extra)


def main():
    # What the panel encodes: the C output must equal these bytes.
    line("hello_request", pb.HelloRequest(client_info="coffee-panel", api_version_major=1, api_version_minor=10))
    line("button_command", pb.ButtonCommandRequest(key=0x9ABCDEF0))
    line("switch_command_on", pb.SwitchCommandRequest(key=0x01020304, state=True))
    line("switch_command_off", pb.SwitchCommandRequest(key=0x01020304, state=False))
    line("get_time_response", pb.GetTimeResponse(epoch_seconds=1767225600))
    # What the panel decodes.
    line("hello_response", pb.HelloResponse(api_version_major=1, api_version_minor=14,
                                            server_info="fake 2026.1.0", name="coffee-machine",
                                            keepalive_interval=60))
    line("auth_response_bad", pb.AuthenticationResponse(invalid_password=True))
    line("list_button", pb.ListEntitiesButtonResponse(object_id="make_espresso", key=0xDEADBEEF,
                                                      name="Make Espresso", icon="mdi:coffee",
                                                      disabled_by_default=True, device_class="restart",
                                                      device_id=7),
         "make_espresso", 0xDEADBEEF, "Make_Espresso")
    line("list_switch", pb.ListEntitiesSwitchResponse(object_id="power", key=1, name="Power",
                                                      assumed_state=True, entity_category=1),
         "power", 1, "Power")
    line("list_text_sensor", pb.ListEntitiesTextSensorResponse(object_id="status", key=0x80000000,
                                                               name="Status", device_class=""),
         "status", 0x80000000, "Status")
    line("list_sensor", pb.ListEntitiesSensorResponse(object_id="cups", key=42, name="Cups",
                                                      unit_of_measurement="x", accuracy_decimals=2),
         "cups", 42, "Cups")
    # Newer devices may leave object_id empty: the client derives it from the name.
    for i, name in enumerate(["Make Espresso 2x", "Caf\u00e9 Cr\u00e8me", "Play/Pause"]):
        oid = compute_object_id(name)
        line(f"list_noid_{i}", pb.ListEntitiesButtonResponse(key=100 + i, name=name), oid, 100 + i,
             name.replace(" ", "_"))
    line("text_state", pb.TextSensorStateResponse(key=0x80000000, state="Brewing Espresso"),
         "Brewing_Espresso", 0)
    line("text_state_missing", pb.TextSensorStateResponse(key=5, state="", missing_state=True, device_id=3),
         "-", 1)
    line("text_state_long", pb.TextSensorStateResponse(key=6, state="\u00e9" * 80), "-", 0)
    line("switch_state", pb.SwitchStateResponse(key=1, state=True, device_id=2), 1, 0)
    line("switch_state_missing", pb.SwitchStateResponse(key=1, missing_state=True), 0, 1)
    line("sensor_state", pb.SensorStateResponse(key=42, state=12.5), struct.pack("<f", 12.5).hex())


if __name__ == "__main__":
    main()
