#!/bin/sh
# Usage: tools/test_ha/run.sh [start|stop]
# Listens on 127.0.0.1:8124; set TEST_HA_HOST=0.0.0.0 to let a panel on the LAN connect.
set -eu
DIR=${TEST_HA_DIR:-${TMPDIR:-/tmp}/coffee_panel_test_ha}
PIDFILE="$DIR/hass.pid"
URL=http://127.0.0.1:8124

running() { [ -f "$PIDFILE" ] && kill -0 "$(cat "$PIDFILE")" 2>/dev/null; }

case "${1:-start}" in
start)
    running && { echo "already running (pid $(cat "$PIDFILE"))"; exit 0; }
    case "${TEST_HA_HOST:-127.0.0.1}" in
    127.0.0.1 | ::1 | localhost) ;;
    *) # before onboarding, anyone who can reach the server can create the owner account
        [ -f "$DIR/token.txt" ] || { echo "run onboard.py on 127.0.0.1 before using a non-loopback TEST_HA_HOST" >&2; exit 1; } ;;
    esac
    curl -s -o /dev/null "$URL" && { echo "port 8124 is used by another program" >&2; exit 1; }
    # HA 2026.12 keeps the YAML http settings as "pending" until confirmed in its UI, and after 5 min goes back to
    # the "stable" ones: port 8123 on every interface. Make the YAML ones (8124, TEST_HA_HOST) the stable ones.
    if [ -f "$DIR/config/.storage/http" ]; then
        "$DIR/venv/bin/python" -I - "$DIR/config/.storage/http" <<'EOF'
import json, sys
p = sys.argv[1]
d = json.load(open(p))
pending = d["data"].get("pending")
if pending:
    pending["error"] = None
    d["data"]["stable"], d["data"]["pending"] = pending, None
    json.dump(d, open(p, "w"), indent=2)
EOF
    fi
    TEST_HA_HOST=${TEST_HA_HOST:-127.0.0.1} nohup "$DIR/venv/bin/hass" -c "$DIR/config" \
        >"$DIR/hass.log" 2>&1 &
    echo $! >"$PIDFILE"
    i=0
    until curl -s -o /dev/null "$URL/api/onboarding" || curl -s -o /dev/null "$URL/api/"; do
        i=$((i + 1))
        { [ $i -lt 300 ] && running; } || { echo "start failed, see $DIR/hass.log" >&2; exit 1; }
        sleep 1
    done
    echo "running on $URL (pid $(cat "$PIDFILE"), log $DIR/hass.log)"
    ;;
stop)
    running || { echo "not running"; rm -f "$PIDFILE"; exit 0; }
    kill "$(cat "$PIDFILE")"
    i=0
    while running && [ $i -lt 60 ]; do i=$((i + 1)); sleep 1; done
    rm -f "$PIDFILE"
    echo stopped
    ;;
*) echo "usage: $0 [start|stop]" >&2; exit 2 ;;
esac
