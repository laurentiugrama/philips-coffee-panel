#!/bin/sh
# Builds and runs the host tests (plain C, sanitizers on). Exits non-zero on any failure.
set -e
cd "$(dirname "$0")/.."
CJSON="${CJSON_DIR:-$HOME/.platformio/packages/framework-espidf/components/json/cJSON}"
OUT="${TMPDIR:-/tmp}/coffee_test_host"
mkdir -p "$OUT"
cc -std=gnu11 -c -w -O1 -I"$CJSON" "$CJSON/cJSON.c" -o "$OUT/cJSON.o"
cc -std=gnu11 -Wall -Wextra -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -Ifirmware/main/model -Ifirmware/main/hub -Ifirmware/main/services -I"$CJSON" \
    test/host/test_logic.c test/host/stubs.c \
    firmware/main/model/model.c firmware/main/model/status.c firmware/main/model/maint.c firmware/main/model/chart.c \
    firmware/main/hub/demo.c firmware/main/hub/backend.c firmware/main/hub/roles.c firmware/main/services/settings.c "$OUT/cJSON.o" -lm -o "$OUT/test_logic"
"$OUT/test_logic"
cc -std=gnu11 -Wall -Wextra -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -Ifirmware/main/model -Ifirmware/main/hub -Ifirmware/main/services -I"$CJSON" \
    test/host/test_parse.c test/host/stubs.c test/host/nvs_mem.c firmware/main/model/store.c \
    firmware/main/hub/coffee_parse.c firmware/main/hub/hub_coffee.c firmware/main/hub/ha_discovery.c \
    firmware/main/model/model.c firmware/main/model/status.c firmware/main/model/maint.c firmware/main/model/chart.c \
    firmware/main/hub/demo.c firmware/main/hub/backend.c firmware/main/hub/roles.c firmware/main/services/settings.c "$OUT/cJSON.o" -lm -o "$OUT/test_parse"
# -Wno-format-truncation: GCC's guess that a bounded snprintf "may be truncated" differs between GCC versions;
# the truncation is safe and intended (labels, messages), so only clang and GCC's other warnings gate here.
cc -std=gnu11 -Wall -Wextra -Werror -Wno-format-truncation -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -Ifirmware/main/model -Ifirmware/main/hub -Ifirmware/main/services -I"$CJSON" \
    test/host/test_ha.c test/host/stubs.c test/host/nvs_mem.c firmware/main/model/store.c \
    firmware/main/hub/coffee_parse.c firmware/main/hub/hub_coffee.c firmware/main/hub/ha_discovery.c \
    firmware/main/model/model.c firmware/main/model/status.c firmware/main/model/maint.c firmware/main/model/chart.c \
    firmware/main/hub/demo.c firmware/main/hub/backend.c firmware/main/hub/roles.c firmware/main/services/settings.c "$OUT/cJSON.o" -lm -o "$OUT/test_ha"
"$OUT/test_ha" test/host
cc -std=gnu11 -Wall -Wextra -Werror -Wno-format-truncation -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -Ifirmware/main/model -Ifirmware/main/hub -Ifirmware/main/services -I"$CJSON" \
    test/host/test_web.c test/host/stubs.c firmware/main/services/web_api.c firmware/main/services/settings.c firmware/main/hub/roles.c \
    "$OUT/cJSON.o" -lm -o "$OUT/test_web"
"$OUT/test_web"
python3 tools/test_panel_conf.py
"$OUT/test_parse"
cc -std=gnu11 -Wall -Wextra -Werror -Wno-format-truncation -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -Ifirmware/main/model -I"$CJSON" \
    test/host/test_store.c test/host/stubs.c firmware/main/model/store.c firmware/main/model/model.c "$OUT/cJSON.o" -lm -o "$OUT/test_store"
"$OUT/test_store"
cc -std=gnu11 -Wall -Wextra -Werror -Wno-format-truncation -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -Ifirmware/main/ui test/host/test_qr.c firmware/main/ui/qr.c -o "$OUT/test_qr"
"$OUT/test_qr" test/host/qr_reference.txt

# ---- direct mode: ESPHome native API client (Noise, protobuf, end to end against the fake device) ----
MBEDTLS="${MBEDTLS_DIR:-$(brew --prefix mbedtls@3 2>/dev/null || true)}"
if [ ! -f "$MBEDTLS/include/mbedtls/chachapoly.h" ]; then
    echo "test_host: mbedTLS 3.x not found. Install it (brew install mbedtls@3) or set MBEDTLS_DIR." >&2
    exit 1
fi
DIRECT_CC="cc -std=gnu11 -Wall -Wextra -Werror -Wno-format-truncation -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined -I$MBEDTLS/include -Ifirmware/main/hub"
MBEDCRYPTO="$MBEDTLS/lib/libmbedcrypto.a"
$DIRECT_CC test/host/test_noise_vectors.c firmware/main/hub/noise.c "$MBEDCRYPTO" -o "$OUT/test_noise_vectors"
"$OUT/test_noise_vectors" test/host/noise_vectors.txt
$DIRECT_CC test/host/test_pb_roundtrip.c firmware/main/hub/esphome_pb.c -o "$OUT/test_pb_roundtrip"
"$OUT/test_pb_roundtrip" test/host/esphome_pb_fixtures.txt
$DIRECT_CC test/host/test_direct_e2e.c firmware/main/hub/esphome_api.c firmware/main/hub/esphome_pb.c \
    firmware/main/hub/noise.c "$MBEDCRYPTO" -o "$OUT/test_direct_e2e"
# direct.c (BACKEND_DIRECT) with the model, the store and the settings
DIRECT_APP="-Ifirmware/main/model -Ifirmware/main/services -I$CJSON test/host/stubs.c firmware/main/hub/direct.c \
    firmware/main/hub/esphome_api.c firmware/main/hub/esphome_pb.c firmware/main/hub/noise.c firmware/main/model/model.c \
    firmware/main/model/status.c firmware/main/model/store.c firmware/main/hub/roles.c firmware/main/hub/backend.c \
    firmware/main/services/settings.c $OUT/cJSON.o $MBEDCRYPTO -lm"
$DIRECT_CC test/host/test_direct_map.c $DIRECT_APP -o "$OUT/test_direct_map"
"$OUT/test_direct_map"
$DIRECT_CC test/host/test_direct.c $DIRECT_APP -o "$OUT/test_direct"
$DIRECT_CC test/host/test_direct_frames.c firmware/main/hub/esphome_api.c firmware/main/hub/esphome_pb.c \
    firmware/main/hub/noise.c "$MBEDCRYPTO" -o "$OUT/test_direct_frames"
"$OUT/test_direct_frames"

# The fake device needs aioesphomeapi and noiseprotocol: FAKE_ESPHOME_PYTHON, or a venv made once in $OUT.
# CI: cache $OUT/fake_venv with the key hashFiles('tools/fake_esphome/requirements.txt'), so only
# the first run needs network. Linux: set MBEDTLS_DIR to an mbedTLS 3.x prefix (e.g. /usr with libmbedtls-dev).
PY="${FAKE_ESPHOME_PYTHON:-}"
if [ -z "$PY" ]; then
    PY="$OUT/fake_venv/bin/python"
    if ! cmp -s tools/fake_esphome/requirements.txt "$OUT/fake_venv/requirements.txt" ||
        ! "$PY" -c "import aioesphomeapi, noise" 2>/dev/null; then
        rm -rf "$OUT/fake_venv"
        python3 -m venv "$OUT/fake_venv"
        "$PY" -m pip install -q --disable-pip-version-check -r tools/fake_esphome/requirements.txt
        cp tools/fake_esphome/requirements.txt "$OUT/fake_venv/requirements.txt"
    fi
fi
FAKE_PID=""
trap '[ -n "$FAKE_PID" ] && kill $FAKE_PID 2>/dev/null' EXIT
start_fake() { # args for server.py; sets FAKE_PID and FAKE_PORT (a free port)
    : >"$OUT/fake.out"
    "$PY" tools/fake_esphome/server.py --host 127.0.0.1 --port 0 --brew-seconds 1.5 --transition-seconds 1 \
        --ping-seconds 1 "$@" >"$OUT/fake.out" 2>>"$OUT/fake.log" &
    FAKE_PID=$!
    FAKE_PORT=""
    for _ in $(seq 100); do
        FAKE_PORT=$(sed -n 's/^LISTENING //p' "$OUT/fake.out")
        [ -n "$FAKE_PORT" ] && return 0
        sleep 0.1
    done
    echo "test_host: the fake ESPHome device did not start, see $OUT/fake.log" >&2
    exit 1
}
e2e() { # runs test_direct_e2e; prints its last line, or all of it on failure, and fails the script
    if "$OUT/test_direct_e2e" "$@" >"$OUT/e2e.out" 2>&1; then
        tail -1 "$OUT/e2e.out"
    else
        cat "$OUT/e2e.out" >&2
        echo "test_direct_e2e $* FAILED" >&2
        exit 1
    fi
}
direct() { # runs test_direct like e2e()
    if "$OUT/test_direct" "$@" >"$OUT/direct.out" 2>&1; then
        tail -1 "$OUT/direct.out"
    else
        cat "$OUT/direct.out" >&2
        echo "test_direct $* FAILED" >&2
        exit 1
    fi
}
stop_fake() { kill $FAKE_PID 2>/dev/null || true; wait $FAKE_PID 2>/dev/null || true; FAKE_PID=""; }
: >"$OUT/fake.log"
KEY=$("$PY" -c "import base64, os; print(base64.b64encode(os.urandom(32)).decode())")
OTHER_KEY=$("$PY" -c "import base64, os; print(base64.b64encode(os.urandom(32)).decode())")
start_fake --legacy-auth --ask-time --big-entity
e2e "$FAKE_PORT" --expect-time
e2e "$FAKE_PORT" "$KEY" --expect no_encryption
stop_fake
start_fake --key "$KEY" --no-object-id --big-entity
e2e "$FAKE_PORT" "$KEY"
e2e "$FAKE_PORT" --expect needs_key
e2e "$FAKE_PORT" "$OTHER_KEY" --expect bad_key
stop_fake
start_fake --brew-seconds 3 # long enough to Stop a brew well before it ends
direct "$FAKE_PORT"
stop_fake
start_fake --key "$KEY" --brew-seconds 3
direct "$FAKE_PORT" "$KEY"
stop_fake
start_fake --start-off --transition-seconds 4
direct "$FAKE_PORT" --heat "$FAKE_PID" # kills the fake device
stop_fake
direct "$FAKE_PORT" --dead # the port of the stopped device
start_fake --without latte_macchiato
direct "$FAKE_PORT" --without latte_macchiato
stop_fake
grep -q "ping answered" "$OUT/fake.log" || { echo "test_direct_e2e: the client never answered a device ping" >&2; exit 1; }
