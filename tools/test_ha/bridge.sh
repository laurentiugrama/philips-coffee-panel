#!/bin/sh
# Builds the panel's HA logic for the host (test/host/ha_bridge.c) and runs it against the running test HA
# (tools/test_ha/run.sh, onboard.py first). Presses only the simulated machine. Exits non-zero on failure.
set -eu
cd "$(dirname "$0")/../.."
DIR=${TEST_HA_DIR:-${TMPDIR:-/tmp}/coffee_panel_test_ha}
CJSON="${CJSON_DIR:-$HOME/.platformio/packages/framework-espidf/components/json/cJSON}"
OUT="${TMPDIR:-/tmp}/coffee_test_host"
mkdir -p "$OUT"
cc -std=gnu11 -c -w -O1 -I"$CJSON" "$CJSON/cJSON.c" -o "$OUT/cJSON.o"
cc -std=gnu11 -Wall -Wextra -Werror -g -O1 -fsanitize=address,undefined \
    -Ifirmware/main/model -Ifirmware/main/hub -Ifirmware/main/services -I"$CJSON" \
    test/host/ha_bridge.c test/host/stubs.c test/host/nvs_mem.c firmware/main/model/store.c \
    firmware/main/hub/coffee_parse.c firmware/main/hub/hub_coffee.c firmware/main/hub/ha_discovery.c \
    firmware/main/model/model.c firmware/main/model/status.c firmware/main/model/maint.c firmware/main/model/chart.c \
    firmware/main/hub/demo.c firmware/main/hub/backend.c firmware/main/hub/roles.c firmware/main/services/settings.c \
    "$OUT/cJSON.o" -lm -o "$OUT/ha_bridge"
TEST_HA_DIR="$DIR" "$DIR/venv/bin/python" -B tools/test_ha/panel_bridge.py "$OUT/ha_bridge"
