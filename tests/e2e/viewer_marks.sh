#!/usr/bin/env bash
# Viewer: a highlight takes another colour and goes away again, also one that was in the file already.
# Fails when:
#   - "Highlight" in the menu of a selection makes no mark,
#   - a colour in the menu of a highlight does not change it,
#   - "Remove Highlight" does not take it away, or undo does not bring it back,
#   - the saved file does not hold the highlight, or still holds one that was removed before the save,
#   - a save ends undo, or a document that is back as it was saved asks to be saved again.
# Writes viewer-*.log and the pictures 1-selection.png, 2-mark.png, 3-colors.png and 4-dark-paper.png to $OUT
# (default ./artifacts/viewer-marks).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/viewer-marks}
source "$(dirname "$0")/lib.sh"
VIEWER=${VIEWER:-$ROOT/apps/viewer/build/andromeda-viewer}
PREVIEW_HELPER=${PREVIEW_HELPER:-$ROOT/apps/viewer/build/subprojects/andromeda-preview/andromeda-preview-helper}
APP=dev.andromeda.Viewer
boot_headless 1

fail() { echo "FAIL: $*"; exit 1; }
FILE=$RUNTIME/home/docs/Trail.pdf
mkdir -p "$(dirname "$FILE")"
python3 -I - "$FILE" <<'PY'
import cairo, sys
s = cairo.PDFSurface(sys.argv[1], 595, 842)
c = cairo.Context(s)
c.set_font_size(30); c.move_to(72, 90); c.show_text("Over the pass")
c.set_font_size(15)
for i in range(33):
    c.move_to(72, 130 + i * 21); c.show_text("The trail leaves the road at the stone arch and drops to the river.")
c.show_page()
s.finish()
PY

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
WAIT_S=5
win() { run "$ANDROMEDA" windows --json | jq -c "[.. | objects | select(.app_id? == \"$APP\")][0] // empty"; }
mapped() { local w; w=$(win); [[ -n $w && $(jq .w <<< "$w") -gt 0 ]]; }
unmapped() { [[ -z $(win) ]]; }
# The log holds the line at least so many times.
logged() { (($(grep -c "$2" "$OUT/viewer-$1.log") >= ${3:-1})); }
start() { # name
  run env DBUS_SESSION_BUS_ADDRESS="$BUS" ANDROMEDA_PREVIEW_HELPER="$PREVIEW_HELPER" ANDROMEDA_LOG_LEVEL=debug \
    "$VIEWER" "$FILE" > "$OUT/viewer-$1.log" 2>&1 &
  wait_for "no Viewer window ($1)" mapped
  wait_for "page 1 was not rendered ($1)" logged "$1" "shown pdf page 1"
}
action() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Viewer \
    -m org.freedesktop.Application.ActivateAction "$1" "[]" '{}' > /dev/null
}
pointer() { run "$ROOT/compositor/build-debug/tests/pointer-client" 1280 720 "$@" > /dev/null; }
# A point on the text, right of the sidebar and past the middle of the window.
spot() { local w; w=$(win); X=$(jq '.x + (.w * 0.6 | floor)' <<< "$w"); Y=$(jq '.y + (.h * 0.4 | floor)' <<< "$w"); }
menu() { spot; pointer move "$X" "$Y" pause 200 press 273 pause 60 release 273; sleep 0.6; }
newest() { [[ $(grep -o "page 1 has [0-9]* marks" "$OUT/viewer-$1.log" | tail -1) == "page 1 has $2 marks" ]]; }

start first
wait_for "the file has marks before any was made" newest first 0
action edit.select-all
sleep 0.5
menu
run grim "$OUT/1-selection.png"
run wtype -k Down -k Down -k Return # Copy, Highlight
wait_for "Highlight made no mark" logged first "annotated page 1 kind 1"
wait_for "the page does not list the highlight" newest first 1
menu
run grim "$OUT/2-mark.png"
pointer move $((X + 6 + 24 * 3 + 12)) $((Y + 20)) pause 200 press 272 pause 60 release 272 # the fourth colour
wait_for "a colour in the menu did not change the highlight" logged first "has another colour"
menu
run grim "$OUT/3-colors.png"
run wtype -k Escape
action file.save
wait_for "the file was not saved" logged first "saved "
action window.close
wait_for "the window did not close" unmapped
echo "PASS a highlight in another colour, saved"

start second
wait_for "the saved file does not hold the highlight" newest second 1
menu
run wtype -k Down -k Return # Remove Highlight
wait_for "Remove Highlight left the highlight" newest second 0
action edit.undo
wait_for "undo did not bring the highlight back" newest second 1
action view.dark-paper
sleep 1
run grim "$OUT/4-dark-paper.png"
action edit.redo
wait_for "redo did not remove it again" newest second 0
action file.save
wait_for "the file was not saved without it" logged second "saved "
action edit.undo # also past a save
wait_for "undo after the save did not bring the highlight back" newest second 1
action edit.redo # as saved: closing asks nothing
wait_for "redo after the save did not remove it again" newest second 0
action window.close
wait_for "the window did not close" unmapped

start third
sleep 0.5
newest third 0 || fail "the saved file still holds the removed highlight"
echo "PASS a highlight from the file is removed, comes back with undo and leaves the file with a save"
