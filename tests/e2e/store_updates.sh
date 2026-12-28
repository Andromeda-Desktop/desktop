#!/usr/bin/env bash
# The app store's page of updates end to end, over stand-ins for the store's service (store_stub.py) and the system's
# updates (mock_update.py), in the real shell at scale 2: Update all takes the plain ones and leaves the one that wants
# more, one that fails does not stop the rest, a version can be kept, and the system updates by itself. Shots and logs
# go to $OUT.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/store-updates}
E2E_DIR=$(cd "$(dirname "$0")" && pwd)
source "$E2E_DIR/lib.sh"
STORE=${STORE:-$ROOT/apps/store/build/andromeda-app-store}
POINTER=$ROOT/compositor/build-debug/tests/pointer-client
[[ -x $STORE ]] || { echo "skip: no $STORE"; exit 77; }
STUB=$RUNTIME/store
H=$RUNTIME/home
mkdir -p "$STUB" "$RUNTIME/dbus-services" "$H"
touch "$STUB/updates"
sed "s|</busconfig>|<servicedir>$RUNTIME/dbus-services</servicedir></busconfig>|" \
  "$E2E_DIR/private-bus.conf" > "$RUNTIME/activation-bus.conf"
cat > "$RUNTIME/dbus-services/org.andromeda.Store1.service" <<SERVICE
[D-BUS Service]
Name=org.andromeda.Store1
Exec=/usr/bin/python3 -I "$E2E_DIR/store_stub.py" "$STUB"
SERVICE
PRIVATE_BUS_CONFIG="$RUNTIME/activation-bus.conf" boot_headless 1
printf '\n[output.HEADLESS-1]\nmode = "2880x1800@60"\nscale = 2\n' >> "$RUNTIME/andromeda.toml"
# The places this script clicks and measures are those of interface size 1, not of the default (1.1).
printf '\n[accessibility]\nui_scale = 1.0\n' >> "$H/.config/andromeda/shell/config.toml"

export STORE POINTER STUB H
MOCK=$E2E_DIR/mock_update.py
export MOCK
BEFORE_NOCTALIA='
  python3 "$MOCK" "$OUT/system-calls.txt" > "$OUT/mock.log" 2>&1 &
  WAIT_S=5 wait_for "mock update did not start" grep -q ready "$OUT/mock.log"
' with_noctalia '
  WAIT_S=5
  fail() { echo "FAIL: $*" >&2; exit 1; }
  store() { HOME="$H" XDG_CONFIG_HOME="$H/.config" LC_ALL=C.UTF-8 ANDROMEDA_LOG_LEVEL=debug "$STORE" "$@"; }
  window() { "$ANDROMEDA" windows --json | jq -c "[.. | objects | select(.app_id? == \"dev.andromeda.AppStore\")][0] // empty"; }
  # A click at a point of the window; negative x counts from its right edge.
  click() {
    local x y w
    read -r x y w <<< "$(window | jq -r "[.x, .y, .w] | map(floor) | @tsv")"
    "$POINTER" 1440 900 move $((x + ($1 < 0 ? w : 0) + $1)) $((y + $2)) click 272 > /dev/null
  }
  called() { grep -qx "$1" "$STUB/calls" 2> /dev/null; }
  shot() { sleep 0.7; settle_shell; grim "$OUT/$1.png"; }
  "$ANDROMEDA" msg config-reload > /dev/null
  scale_is_2() { "$ANDROMEDA" outputs --json | jq -e ".[0].scale == 2" > /dev/null; }
  wait_for "the output did not take scale 2" scale_is_2
  "$NOCTALIA" msg config-set dock.enabled false > /dev/null || true
  "$NOCTALIA" msg theme-mode-set light > /dev/null

  : > "$OUT/system-calls.txt"
  store --action=updates > "$OUT/store.log" 2>&1 &
  app=$!
  wait_for "the store drew no first frame" grep -q "first frame" "$OUT/store.log"
  wait_for "the store did not follow the light scheme" grep -q "scheme light" "$OUT/store.log"
  shot updates-light

  # Every app by itself. The third wants more than its last version could, so Update all leaves it alone.
  click -116 88
  wait_for "Update all did not take the plain ones" called "UpdateShared"
  called "Update org.blender.Blender" && called "Update org.mozilla.firefox" || fail "Update all left one out"
  called "Update org.inkscape.Inkscape" && fail "an update that wants more came without a yes"
  shot running-light
  touch "$STUB/go"
  sleep 4
  shot done-light
  click -218 306
  wait_for "Keep did not reach the store" called "Keep org.inkscape.Inkscape True"
  shot kept-light

  # The system goes through the update helper, and asks for the password there.
  click -85 468
  wait_for "the system update did not start" grep -q "^Upgrade False" "$OUT/system-calls.txt"
  sleep 1.5
  shot system-light

  "$NOCTALIA" msg theme-mode-set dark > /dev/null
  wait_for "the store did not follow the dark scheme" grep -q "scheme dark" "$OUT/store.log"
  shot updates-dark
  kill -0 "$app" || fail "the store ended by itself"
  kill "$app"; wait "$app" 2> /dev/null || true
'
echo "PASS; artifacts: $OUT"
