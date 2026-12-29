#!/bin/sh
# Builds a throwaway Home Assistant (venv + config) for testing the Coffee Panel package.
# Usage: tools/test_ha/setup.sh [--fresh]   (--fresh wipes the config, database and tokens)
# TEST_HA_DIR overrides the location.
# Then:  tools/test_ha/run.sh
#        $TEST_HA_DIR/venv/bin/python -B tools/test_ha/onboard.py   (once)
#        $TEST_HA_DIR/venv/bin/python -B tools/test_ha/verify.py
#        tools/test_ha/run.sh stop
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
DIR=${TEST_HA_DIR:-${TMPDIR:-/tmp}/coffee_panel_test_ha}

[ "${1:-}" = "--fresh" ] && rm -rf "$DIR/config" "$DIR/token.txt" "$DIR/admin_token.txt" "$DIR/admin_password.txt"
mkdir -p "$DIR/config/packages" "$DIR/config/blueprints/automation/coffee_panel"
chmod 700 "$DIR"
[ -x "$DIR/venv/bin/python" ] || uv venv -p 3.14 "$DIR/venv"
[ -x "$DIR/venv/bin/hass" ] || uv pip install --python "$DIR/venv/bin/python" homeassistant

cp "$HERE/config/configuration.yaml" "$DIR/config/configuration.yaml"
# Symlinks, so edits in the repository apply on the next restart.
ln -sf "$ROOT/homeassistant/coffee_panel.yaml" "$DIR/config/packages/coffee_panel.yaml"
ln -sf "$HERE/config/sim_machine.yaml" "$DIR/config/packages/sim_machine.yaml"
ln -sf "$ROOT/homeassistant/blueprints/automation/coffee_panel_count_drinks.yaml" \
    "$DIR/config/blueprints/automation/coffee_panel/coffee_panel_count_drinks.yaml"
echo "Test HA ready in $DIR"
