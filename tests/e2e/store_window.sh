#!/usr/bin/env bash
# The app store's window end to end, over a stand-in for the store's service (store_stub.py), in the real shell at
# scale 2. Home, a comparison, a place and an app's page draw in light and dark; an address opens its app in the window
# that runs; a switch takes a permission away; Install shows how far it is and turns into Open, which starts the app;
# Remove can be taken back, and says when it fails; typing finds apps, and Escape goes back. Shots and logs go to $OUT.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/store-window}
E2E_DIR=$(cd "$(dirname "$0")" && pwd)
source "$E2E_DIR/lib.sh"
STORE=${STORE:-$ROOT/apps/store/build/andromeda-app-store}
POINTER=$ROOT/compositor/build-debug/tests/pointer-client
[[ -x $STORE ]] || { echo "skip: no $STORE"; exit 77; }
STUB=$RUNTIME/store
H=$RUNTIME/home
mkdir -p "$STUB/applications" "$RUNTIME/dbus-services" "$H/.local/share"
ln -s "$STUB/applications" "$H/.local/share/applications"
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
with_noctalia '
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
  # A click beside the middle of the window, where a question opens.
  middle() {
    local x y w h
    read -r x y w h <<< "$(window | jq -r "[.x, .y, .w, .h] | map(floor) | @tsv")"
    "$POINTER" 1440 900 move $((x + w / 2 + $1)) $((y + h / 2 + $2)) click 272 > /dev/null
  }
  called() { grep -qx "$1" "$STUB/calls" 2> /dev/null; }
  shot() { sleep 0.7; settle_shell; grim "$OUT/$1.png"; }
  "$ANDROMEDA" msg config-reload > /dev/null
  scale_is_2() { "$ANDROMEDA" outputs --json | jq -e ".[0].scale == 2" > /dev/null; }
  wait_for "the output did not take scale 2" scale_is_2
  "$NOCTALIA" msg config-set dock.enabled false > /dev/null || true
  "$NOCTALIA" msg theme-mode-set light > /dev/null

  store > "$OUT/store.log" 2>&1 &
  app=$!
  wait_for "the store drew no first frame" grep -q "first frame" "$OUT/store.log"
  wait_for "the store did not follow the light scheme" grep -q "scheme light" "$OUT/store.log"
  shot home-light

  # The address of an app goes to the window that is open.
  store appstream:org.gimp.GIMP > /dev/null 2>&1 || fail "a second start did not hand its address over"
  shot app-light
  click -68 449
  wait_for "the switch did not take the files away" called "Refuse org.gimp.GIMP files:host True"
  click -116 92
  wait_for "Install did not reach the store" called "Install org.gimp.GIMP"
  shot installing-light
  touch "$STUB/go"
  wait_for "the app did not arrive" test -e "$STUB/applications/org.gimp.GIMP.desktop"
  shot installed-light
  click -116 92
  wait_for "Open did not start the app" grep -qx org.gimp.GIMP "$STUB/started"
  click -244 92
  wait_for "Remove did not reach the store" called "RemoveSoon org.gimp.GIMP False 10"
  shot remove-light
  # The large button takes it back, as Undo on the message does.
  click -116 92
  wait_for "the removal was not taken back" called "Cancel 2"
  sleep 0.5
  # One that fails says why the app is still here.
  touch "$STUB/stays"
  echo 1 >"$STUB/undo-seconds"
  click -244 92
  sleep 2
  shot stays-light

  # Search, from any page.
  wtype -M ctrl -k f -m ctrl; wtype photoshop
  shot search-light
  wtype -k Escape
  shot back-light

  "$NOCTALIA" msg theme-mode-set dark > /dev/null
  wait_for "the store did not follow the dark scheme" grep -q "scheme dark" "$OUT/store.log"
  shot app-dark
  wtype -M alt -k Home -m alt
  shot home-dark
  click 350 191
  shot compare-dark
  "$NOCTALIA" msg theme-mode-set light > /dev/null
  shot compare-light
  click 60 129
  shot place-light
  kill -0 "$app" || fail "the store ended by itself"
  kill "$app"; wait "$app" 2> /dev/null || true
'
echo "PASS; artifacts: $OUT"
