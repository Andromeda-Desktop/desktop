#!/usr/bin/env bash
# The app store's page of your apps end to end, over a stand-in for the store's service (store_stub.py), in the real
# shell at scale 2: the shell notes the day an app is first in front, the page names the apps nobody opened for three
# months, several go at once, Undo brings them back, and a removal that nobody takes back happens. Shots and logs go to
# $OUT.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/store-your-apps}
E2E_DIR=$(cd "$(dirname "$0")" && pwd)
source "$E2E_DIR/lib.sh"
STORE=${STORE:-$ROOT/apps/store/build/andromeda-app-store}
POINTER=$ROOT/compositor/build-debug/tests/pointer-client
[[ -x $STORE ]] || { echo "skip: no $STORE"; exit 77; }
STUB=$RUNTIME/store
H=$RUNTIME/home
mkdir -p "$STUB/applications" "$RUNTIME/dbus-services" "$H/.local/share" "$H/.local/state/andromeda"
ln -s "$STUB/applications" "$H/.local/share/applications"
touch "$STUB/many"
echo 4 > "$STUB/undo-seconds"
printf '[Desktop Entry]\nType=Application\nName=App Store\nExec=true\n' > "$STUB/applications/dev.andromeda.AppStore.desktop"
# What the shell noted before: Blender, Foliate and Mines were opened, the first one lately.
RECORD=$H/.local/state/andromeda/app-opened
day=$(($(date +%s) / 86400))
printf 'since %s\n%s org.blender.Blender\n%s com.github.johnfactotum.Foliate\n%s org.gnome.Mines\n' \
  $((day - 150)) $((day - 3)) $((day - 118)) $((day - 40)) > "$RECORD"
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

export STORE POINTER STUB H RECORD
with_noctalia '
  WAIT_S=5
  fail() { echo "FAIL: $*" >&2; exit 1; }
  store() { HOME="$H" XDG_CONFIG_HOME="$H/.config" LC_ALL=C.UTF-8 ANDROMEDA_LOG_LEVEL=debug "$STORE" "$@"; }
  window() { "$ANDROMEDA" windows --json | jq -c "[.. | objects | select(.app_id? == \"dev.andromeda.AppStore\")][0] // empty"; }
  # A click at a point of the window; negative numbers count from its right and lower edges.
  click() {
    local x y w h
    read -r x y w h <<< "$(window | jq -r "[.x, .y, .w, .h] | map(floor) | @tsv")"
    "$POINTER" 1440 900 move $((x + ($1 < 0 ? w : 0) + $1)) $((y + ($2 < 0 ? h : 0) + $2)) click 272 > /dev/null
  }
  called() { grep -qx "$1" "$STUB/calls" 2> /dev/null; }
  shot() { sleep 0.7; settle_shell; grim "$OUT/$1.png"; }
  "$ANDROMEDA" msg config-reload > /dev/null
  scale_is_2() { "$ANDROMEDA" outputs --json | jq -e ".[0].scale == 2" > /dev/null; }
  wait_for "the output did not take scale 2" scale_is_2
  "$NOCTALIA" msg config-set dock.enabled false > /dev/null || true
  "$NOCTALIA" msg theme-mode-set light > /dev/null

  store --action=your-apps > "$OUT/store.log" 2>&1 &
  app=$!
  wait_for "the store drew no first frame" grep -q "first frame" "$OUT/store.log"
  wait_for "the store did not follow the light scheme" grep -q "scheme light" "$OUT/store.log"
  shot your-apps-light
  wait_for "the shell did not note that the store was opened" grep -q " dev.andromeda.AppStore$" "$RECORD"
  grep -q " org.gnome.Mines$" "$RECORD" || fail "the shell lost what it knew"

  # Only the ones nobody opened: Firefox, Foliate, FreeCAD, ... by name. Two go, and come back.
  click -112 168
  sleep 0.4
  click 282 281
  click 282 331
  shot chosen-light
  click -309 -60
  wait_for "Remove did not reach the store" called "RemoveSoon com.github.johnfactotum.Foliate org.mozilla.firefox False 10"
  shot removed-light
  click -383 -72
  wait_for "Undo did not reach the store" called "Cancel 2"
  sleep 4
  grep -q "^Removed" "$STUB/calls" && fail "an app went although it was taken back"
  shot undone-light

  # Without an Undo it happens, with the files when the tick is off.
  click 282 281
  sleep 0.4
  click -521 -60
  sleep 0.4
  click -309 -60
  wait_for "the app was not removed" called "Removed org.mozilla.firefox"
  grep -q "^RemoveSoon org.mozilla.firefox True" "$STUB/calls" || fail "the files stayed without the tick"
  shot gone-light

  "$NOCTALIA" msg theme-mode-set dark > /dev/null
  wait_for "the store did not follow the dark scheme" grep -q "scheme dark" "$OUT/store.log"
  shot your-apps-dark
  kill -0 "$app" || fail "the store ended by itself"
  kill "$app"; wait "$app" 2> /dev/null || true
'
echo "PASS; artifacts: $OUT"
