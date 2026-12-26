#!/usr/bin/env bash
# Viewer: a page turned to read it stays turned, and what is on it turns with it.
# Page 1 has a blue strip down its left edge and text beside it; the text gets a yellow highlight while the page is turned.
# Fails when:
#   - the strip is not along the top after "Turn Page Right", or not back at the left after "Turn Page Left",
#   - the highlight made on the turned page does not cover the text beside the strip, turned or not,
#   - a right click on the highlight of a turned page does not reach it,
#   - the document opens again without its turn.
# Writes viewer-*.log and the pictures 1-page.png, 2-turned.png, 3-back.png, 4-again.png and 5-page-view.png to $OUT
# (default ./artifacts/viewer-turn).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/viewer-turn}
source "$(dirname "$0")/lib.sh"
VIEWER=${VIEWER:-$ROOT/apps/viewer/build/andromeda-viewer}
PREVIEW_HELPER=${PREVIEW_HELPER:-$ROOT/apps/viewer/build/subprojects/andromeda-preview/andromeda-preview-helper}
APP=dev.andromeda.Viewer
boot_headless 1

fail() { echo "FAIL: $*"; exit 1; }
FILE=$RUNTIME/home/docs/Scan.pdf
mkdir -p "$(dirname "$FILE")"
python3 -I - "$FILE" <<'PY'
import cairo, sys
s = cairo.PDFSurface(sys.argv[1], 595, 842)
c = cairo.Context(s)
for page in range(2):
    if page == 0:
        c.set_source_rgb(0, 0, 1); c.rectangle(0, 0, 40, 842); c.fill()
    c.set_source_rgb(0, 0, 0); c.set_font_size(15)
    for i in range(33):
        # Lines of three lengths: a highlight of lines all alike is one tall mark, and its round ends reach the strip.
        c.move_to(80, 80 + i * 21); c.show_text("The trail leaves the road at the stone arch and drops to the river."[:60 + i % 3 * 3])
    c.show_page()
s.finish()
PY
# The boxes of the blue and of the yellow in a picture, each as "left top right bottom" ("" without any).
cat > "$RUNTIME/boxes.py" <<'PY'
import cairo, sys
image = cairo.ImageSurface.create_from_png(sys.argv[1])
data, stride = image.get_data(), image.get_stride()
def box(test):
    found = [(x, y) for y in range(0, image.get_height(), 2) for x in range(260, image.get_width(), 2)
             if test(*data[y * stride + x * 4:][:3])]
    return " ".join(str(f(p[axis] for p in found)) for f, axis in ((min, 0), (min, 1), (max, 0), (max, 1))) if found else ""
print(box(lambda b, g, r: b > 220 and g < 40 and r < 40))
print(box(lambda b, g, r: b < 40 and g > 190 and r > 220))
PY

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
WAIT_S=5
win() { run "$ANDROMEDA" windows --json | jq -c "[.. | objects | select(.app_id? == \"$APP\")][0] // empty"; }
mapped() { local w; w=$(win); [[ -n $w && $(jq .w <<< "$w") -gt 0 ]]; }
unmapped() { [[ -z $(win) ]]; }
logged() { grep -q "$2" "$OUT/viewer-$1.log"; }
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
menu() {
  local w
  w=$(win)
  pointer move "$(jq '.x + (.w * 0.6 | floor)' <<< "$w")" "$(jq '.y + (.h * 0.5 | floor)' <<< "$w")" pause 200 press 273 pause 60 release 273
  sleep 0.6
}
newest() { [[ $(grep -o "page 1 has [0-9]* marks" "$OUT/viewer-$1.log" | tail -1) == "page 1 has $2 marks" ]]; }
# The strip is on this side of the page (left or top) and the highlight, when there is one, lies past it.
strip() {
  run grim "$OUT/$2.png"
  local blue=() yellow=()
  { read -ra blue; read -ra yellow; } < <(python3 -I "$RUNTIME/boxes.py" "$OUT/$2.png")
  ((${#blue[@]} == 4)) || return 1
  local wide=$((blue[2] - blue[0])) high=$((blue[3] - blue[1]))
  if [[ $1 == left ]]; then
    ((high > 5 * wide)) && { ((${#yellow[@]} == 0)) || ((yellow[0] > blue[2] && yellow[1] > blue[1] && yellow[3] < blue[3])); }
  else
    ((wide > 5 * high)) && { ((${#yellow[@]} == 0)) || ((yellow[1] > blue[3] && yellow[0] > blue[0] && yellow[2] < blue[2])); }
  fi
}
marked() { [[ -n $(python3 -I "$RUNTIME/boxes.py" "$OUT/$1.png" | sed -n 2p) ]]; }

start first
action view.zoom-page
wait_for "the strip is not at the left of the page" strip left 1-page
action view.turn-right
wait_for "the strip is not on top of the page turned right" strip top 2-turned
wait_for "the turned page has marks before any was made" newest first 0
action edit.select-all
sleep 0.5
menu
run wtype -k Down -k Down -k Return # Copy, Highlight
wait_for "Highlight made no mark" logged first "annotated page 1 kind 1"
wait_for "the page does not list the highlight" newest first 1
run wtype -k Escape
sleep 0.5
wait_for "the highlight is not on the text of the turned page" strip top 2-turned
marked 2-turned || fail "the turned page shows no highlight"
menu
run wtype -k Down -k Return # Remove Highlight
wait_for "a right click on the turned page did not reach the highlight" newest first 0
action edit.undo
wait_for "undo did not bring the highlight back" newest first 1
action view.turn-left
wait_for "the strip is not back at the left, or the highlight not on the text" strip left 3-back
marked 3-back || fail "the page turned back shows no highlight"
echo "PASS a page turns and takes its highlight along"

action view.turn-all-right
wait_for "the pages did not turn" logged first "the others by 90"
wait_for "the strip is not on top after all pages turned" strip top 4-again
action file.save
wait_for "the file was not saved" logged first "saved "
action window.close
wait_for "the window did not close" unmapped
start second
wait_for "the document forgot its turn" strip top 4-again
marked 4-again || fail "the saved file shows no highlight"
echo "PASS the document opens turned as it was left"
action view.page-view
sleep 0.6
run grim "$OUT/5-page-view.png"
