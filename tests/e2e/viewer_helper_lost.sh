#!/usr/bin/env bash
# Viewer: a PDF goes on after its helper process ended, with the marks that were not saved yet.
# Fails when:
#   - no new helper starts, or it draws no page,
#   - a mark made before the helper was killed is not on the page again,
#   - a save after it does not write the marks, or leaves a temporary file,
#   - the document does not go on when helpers end again and again until the Viewer asks.
# Writes viewer-*.log and the picture 1-asks.png to $OUT (default ./artifacts/viewer-helper-lost).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/viewer-helper-lost}
source "$(dirname "$0")/lib.sh"
VIEWER=${VIEWER:-$ROOT/apps/viewer/build/andromeda-viewer}
PREVIEW_HELPER=${PREVIEW_HELPER:-$ROOT/apps/viewer/build/subprojects/andromeda-preview/andromeda-preview-helper}
APP=dev.andromeda.Viewer

boot_headless 1

fail() { echo "FAIL: $*"; exit 1; }
DOCS=$RUNTIME/home/docs
FILE=$DOCS/Trail.pdf
mkdir -p "$DOCS"
pdf() { # file title
  python3 -I - "$1" "$2" <<'PY'
import cairo, sys
s = cairo.PDFSurface(sys.argv[1], 595, 842)
c = cairo.Context(s)
c.set_font_size(30); c.move_to(72, 90); c.show_text(sys.argv[2])
c.set_font_size(15)
for i in range(33):
    c.move_to(72, 130 + i * 21); c.show_text("The trail leaves the road at the stone arch and drops to the river.")
c.show_page()
s.finish()
PY
}
pdf "$FILE" "Over the pass"

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
WAIT_S=5
win() { run "$ANDROMEDA" windows --json | jq -c "[.. | objects | select(.app_id? == \"$APP\")][0] // empty"; }
mapped() { local w; w=$(win); [[ -n $w && $(jq .w <<< "$w") -gt 0 ]]; }
unmapped() { [[ -z $(win) ]]; }
count() { grep -c "$2" "$OUT/viewer-$1.log" || true; }
# The log holds the line at least so many times.
logged() { (($(count "$1" "$2") >= ${3:-1})); }
start() { # name file
  run env DBUS_SESSION_BUS_ADDRESS="$BUS" ANDROMEDA_PREVIEW_HELPER="$PREVIEW_HELPER" ANDROMEDA_LOG_LEVEL=debug \
    "$VIEWER" "$2" > "$OUT/viewer-$1.log" 2>&1 &
  wait_for "no Viewer window ($1)" mapped
  wait_for "page 1 was not rendered ($1)" logged "$1" "shown pdf page 1"
}
action() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Viewer \
    -m org.freedesktop.Application.ActivateAction "$1" "[]" '{}' > /dev/null
}
pointer() { run "$ROOT/compositor/build-debug/tests/pointer-client" 1280 720 "$@" > /dev/null; }
menu() {
  local w x y
  w=$(win); x=$(jq '.x + (.w * 0.6 | floor)' <<< "$w"); y=$(jq '.y + (.h * 0.4 | floor)' <<< "$w")
  pointer move "$x" "$y" pause 200 press 273 pause 60 release 273; sleep 0.6
}
newest() { [[ $(grep -o "page 1 has [0-9]* marks" "$OUT/viewer-$1.log" | tail -1) == "page 1 has $2 marks" ]]; }
SAVED=" saved /"
AGAIN="the document reader started again"
helper() { pgrep -f -- "$PREVIEW_HELPER pdf " > /dev/null; }
no_helper() { ! helper; }
lose_helper() { pkill -KILL -f -- "$PREVIEW_HELPER pdf " || fail "there is no helper to kill"; }

start first "$FILE"
wait_for "the file has marks before any was made" newest first 0
action edit.select-all
sleep 0.5
menu
run wtype -k Down -k Down -k Return # Copy, Highlight
wait_for "the page does not list the highlight" newest first 1

# The next request finds the helper gone.
lose_helper
wait_for "the helper is still there" no_helper
action view.zoom-in
wait_for "no new helper started" logged first "$AGAIN" 1
wait_for "the highlight is not on the page again" newest first 1
action file.save
wait_for "the file was not saved" logged first "$SAVED" 1
[[ -z $(find "$DOCS" -name ".Trail*") ]] || fail "a save left a temporary file: $(ls -A "$DOCS")"
echo "PASS the document goes on with the unsaved highlight"

# A save is the request that finds it gone.
action edit.undo
wait_for "undo did not take the highlight away" newest first 0
lose_helper
action file.save
wait_for "the save did not wait for a new helper" logged first "$SAVED" 2
echo "PASS a save goes on with the new helper"

# No helper can start for a while.
action edit.select-all
sleep 0.5
menu
run wtype -k Down -k Down -k Return
wait_for "the page does not list the second highlight" newest first 1
mv "$PREVIEW_HELPER" "$PREVIEW_HELPER.away"
trap 'mv "$PREVIEW_HELPER.away" "$PREVIEW_HELPER" 2> /dev/null || true; kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
lose_helper
action file.save
wait_for "the Viewer did not ask" logged first "has no document reader any more"
sleep 0.6
run grim "$OUT/1-asks.png"
mv "$PREVIEW_HELPER.away" "$PREVIEW_HELPER"
run wtype -k Return # Try Again
wait_for "Try Again did not go on with the save" logged first "$SAVED" 3
echo "PASS Try Again goes on, and saves"

action window.close
wait_for "the window did not close" unmapped
start second "$FILE"
wait_for "the file does not hold the highlight" newest second 1
echo "PASS the marks are in the saved file"
