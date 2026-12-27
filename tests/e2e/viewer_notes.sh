#!/usr/bin/env bash
# Viewer: lines under words, shapes, and what people say about a mark: comments, answers and "done".
# Fails when:
#   - dragging over words with Underline or Strike Out makes no mark,
#   - a box or an arrow is not drawn, a box does not go where it is dragged, or Delete leaves the one in hand,
#   - "Comment..." in the menu of a mark takes no words, or the next words are not an answer to them,
#   - "Mark as Done" does not mark it, or the saved file does not hold all of this.
# Writes viewer-*.log and the pictures 1-shapes.png, 2-card.png and 3-again.png to $OUT (default ./artifacts/viewer-notes).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/viewer-notes}
source "$(dirname "$0")/lib.sh"
VIEWER=${VIEWER:-$ROOT/apps/viewer/build/andromeda-viewer}
PREVIEW_HELPER=${PREVIEW_HELPER:-$ROOT/apps/viewer/build/subprojects/andromeda-preview/andromeda-preview-helper}
APP=dev.andromeda.Viewer
boot_headless 1

fail() { echo "FAIL: $*"; exit 1; }
FILE=$RUNTIME/home/docs/Review.pdf
mkdir -p "$(dirname "$FILE")"
python3 -I - "$FILE" <<'PY'
import cairo, sys
s = cairo.PDFSurface(sys.argv[1], 595, 842)
c = cairo.Context(s)
c.set_font_size(30); c.move_to(72, 90); c.show_text("Over the pass")
c.set_font_size(15)
for i in range(12):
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

# From a point of the window to another, in parts of its size.
drag() {
  local w x0 y0 x1 y1
  w=$(win)
  x0=$(jq ".x + (.w * $1 | floor)" <<< "$w"); y0=$(jq ".y + (.h * $2 | floor)" <<< "$w")
  x1=$(jq ".x + (.w * $3 | floor)" <<< "$w"); y1=$(jq ".y + (.h * $4 | floor)" <<< "$w")
  pointer move "$x0" "$y0" pause 200 press 272 pause 60 move $(((x0 + x1) / 2)) $(((y0 + y1) / 2)) pause 60 move "$x1" "$y1" pause 60 release 272
  sleep 0.8
}
said() { [[ $(grep -o "[0-9]* marks in the document, [0-9]* done" "$OUT/viewer-$1.log" | tail -1) == "$2 marks in the document, $3 done" ]]; }

start first
action mark.underline
sleep 0.5
drag 0.4 0.4 0.8 0.4
wait_for "Underline made no mark" logged first "annotated page 1 kind 7"
action edit.undo
wait_for "undo left the line" newest first 0
action mark.strike
drag 0.4 0.4 0.8 0.4
wait_for "Strike Out made no mark" logged first "annotated page 1 kind 8"
action mark.box
drag 0.45 0.6 0.6 0.75
wait_for "no box was drawn" logged first "annotated page 1 kind 11"
drag 0.45 0.68 0.55 0.68 # by its left side
wait_for "the box was not moved" logged first "change 75 on 1 pages"
action mark.arrow
drag 0.85 0.8 0.7 0.7
wait_for "no arrow was drawn" logged first "annotated page 1 kind 9"
wait_for "the page does not list all three" newest first 3
run grim "$OUT/1-shapes.png"
run wtype -k Delete
wait_for "Delete left the arrow in hand" newest first 2
echo "PASS lines through words and shapes are drawn, moved and removed"

action tool.read
sleep 0.5
menu
run wtype -k Down -k Down -k Return # Remove Mark, Comment...
sleep 0.8
run wtype "Is this still so?" -k Return
wait_for "the comment was not written" logged first "change 73 on"
sleep 1
run wtype "Yes, until spring" -k Return
wait_for "the answer was not written" logged first "change 73 on" 2
run grim "$OUT/2-card.png"
run wtype -k Escape
sleep 0.5
menu
run wtype -k Down -k Down -k Down -k Return # Mark as Done
wait_for "the mark is not done" said first 2 1
action file.save
wait_for "the file was not saved" logged first "saved "
action window.close
wait_for "the window did not close" unmapped

start second
wait_for "the saved file does not say what was done" said second 2 1
spot
pointer move "$X" "$Y" pause 200 press 272 pause 60 release 272
wait_for "the saved comment and its answer are not there" logged second "says 17 bytes, 1 answers"
run grim "$OUT/3-again.png"
echo "PASS a mark is commented, answered and done, also in the saved file"
