#!/usr/bin/env bash
# Settings › Software Update against mock Update1 + UpdateHelper1 (tests/e2e/mock_update.py) and the stand-in for the
# store's service (store_stub.py): the news-gated page, a click on "I have read this" (helper then session MarkNewsRead),
# a click on Update Now (Upgrade false, progress, Finished, re-check; the app that wants more access waits for a click on
# Allow and update), and an upgrade another client starts (running, restart needed: the package log names a kernel).
# settings_update_restart.sh has an update from a terminal and restarts. Light/dark screenshots in $OUT.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/settings-update}
source "$(dirname "$0")/lib.sh"
export POINTER=$ROOT/compositor/build-debug/tests/pointer-client
boot_headless 1
: > "$OUT/calls.txt"
MOCK="$(cd "$(dirname "$0")" && pwd)/mock_update.py"
export MOCK_NEWS=1
STUB=$RUNTIME/store
export STUB
mkdir -p "$STUB"
echo org.blender.Blender org.inkscape.Inkscape > "$STUB/updates"
touch "$STUB/go"
# A stub flatpak: only the store updates apps, and the test must never touch real installations.
mkdir -p "$OUT/bin"
printf '#!/bin/sh\necho "flatpak $*" >> "%s"\n' "$OUT/calls.txt" > "$OUT/bin/flatpak"
chmod +x "$OUT/bin/flatpak"
BEFORE_NOCTALIA='
  export PATH="$OUT/bin:$PATH"
  python3 '"$MOCK"' "$OUT/calls.txt" > "$OUT/mock.log" 2>&1 &
  python3 '"$(dirname "$MOCK")"'/store_stub.py "$STUB" > "$OUT/store.log" 2>&1 &
  WAIT_S=5 wait_for "mock update did not start" grep -q ready "$OUT/mock.log"
  start_andromeda_system
' with_noctalia '
  helper() { dbus-send --session --type=method_call --print-reply --dest="$1" "$2" "$3" "${@:4}" > /dev/null; }
  "$NOCTALIA" msg settings-open software-update > /dev/null
  wait_calls GetAll 1
  for mode in light dark; do
    "$NOCTALIA" msg theme-mode-set "$mode" > /dev/null
    sleep 0.5
    grim "$OUT/update-news-$mode.png"
  done
  # Positions on the 1280x720 headless output (screenshots in $OUT show them).
  "$POINTER" 1280 720 move 1106 304 click 272 > /dev/null    # I have read this
  wait_calls HelperMarkNewsRead 1
  wait_calls "^MarkNewsRead" 1
  wait_calls GetAll 2
  sleep 0.5
  grim "$OUT/update-available-dark.png"
  "$POINTER" 1280 720 move 1120 236 click 272 > /dev/null    # Update now
  wait_calls "^Upgrade False" 1
  called() { grep -qx "$1" "$STUB/calls" 2> /dev/null; }
  WAIT_S=5
  wait_for "Update Now did not update an app" called "Update org.blender.Blender"
  wait_for "Update Now did not update what apps share" called UpdateShared
  wait_calls "^Check" 1
  sleep 0.5
  grim "$OUT/update-clicked-dark.png"
  wait_calls "^GetAll" 4
  sleep 1.6  # real time: the mock answers a check after 1 s
  grim "$OUT/update-asks-dark.png"
  if called "Update org.inkscape.Inkscape.*"; then echo "FAIL: an app that wants more access was updated unasked"; exit 1; fi
  "$POINTER" 1280 720 move 1103 430 click 272 > /dev/null    # Allow and update
  wait_for "Allow and update did not update the app" called "Update org.inkscape.Inkscape files:host"
  sleep 2
  grim "$OUT/update-allowed-dark.png"
  helper org.andromeda.UpdateHelper1 /org/andromeda/UpdateHelper1 dsk.test.Update.EmitProgress string:install int32:40 string:mesa
  sleep 0.5
  grim "$OUT/update-running-dark.png"
  helper org.andromeda.UpdateHelper1 /org/andromeda/UpdateHelper1 org.andromeda.UpdateHelper1.Upgrade boolean:false
  wait_calls "^Check" 4
  sleep 1.6  # real time: the mock answers a check after 1 s
  WAIT_S=5 wait_for "a kernel update did not ask for a restart" grep -q "installed updates need a restart: system" "$OUT/noctalia.log"
  grim "$OUT/update-restart-dark.png"
  "$NOCTALIA" msg theme-mode-set light > /dev/null
  sleep 0.5
  grim "$OUT/update-restart-light.png"
'
grep -n "^flatpak update" "$OUT/calls.txt" && { echo "FAIL: Settings updated apps past the store"; exit 1; }
grep -n "software-update" "$OUT/noctalia.log" | grep -i -E "warn|error" && { echo "FAIL: software-update warnings"; exit 1; }
echo PASS
