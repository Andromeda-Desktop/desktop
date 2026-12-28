#!/usr/bin/env bash
# Viewer: a selection goes on while the document scrolls. Four pages of numbered lines; every drag has to copy the lines
# it went over, each once and in their order.
# Fails when:
#   - scrolling with the button held leaves the selection where it was, or ends it with its page,
#   - a drag held still at the lower or upper edge scrolls nothing,
#   - a drag down and to the left takes more than the words from its start to its end,
#   - words chosen over the end of a page are not marked on both pages,
#   - the same drags fail in the text that fits the window.
# Writes viewer.log, what each drag copied (*.txt) and a picture after each (*.png) to $OUT (default
# ./artifacts/viewer-select-scroll).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/viewer-select-scroll}
source "$(dirname "$0")/lib.sh"
VIEWER=${VIEWER:-$ROOT/apps/viewer/build/andromeda-viewer}
PREVIEW_HELPER=${PREVIEW_HELPER:-$ROOT/apps/viewer/build/subprojects/andromeda-preview/andromeda-preview-helper}
APP=dev.andromeda.Viewer
boot_headless 1

FILE=$RUNTIME/home/docs/Lines.pdf
mkdir -p "$(dirname "$FILE")"
python3 -I - "$FILE" <<'PY'
import cairo, sys
s = cairo.PDFSurface(sys.argv[1], 595, 842)
c = cairo.Context(s)
c.set_font_size(12)
for page in range(4):
    for i in range(40):
        c.move_to(60, 70 + i * 18)
        c.show_text(f"Line{page * 40 + i + 1:03d} the trail leaves the road at the stone arch and drops to the river.")
    c.show_page()
s.finish()
PY

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
WAIT_S=8
win() { run "$ANDROMEDA" windows --json | jq -c "[.. | objects | select(.app_id? == \"$APP\")][0] // empty"; }
mapped() { local w; w=$(win); [[ -n $w && $(jq .w <<< "$w") -gt 0 ]]; }
logged() { grep -q "$1" "$OUT/viewer.log"; }
action() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Viewer \
    -m org.freedesktop.Application.ActivateAction "$1" "${2:-[]}" '{}' > /dev/null
}
pointer() { run "$ROOT/compositor/build-debug/tests/pointer-client" 1280 720 "$@" > /dev/null; }

home() { run wtype -s 300 -k Home -s 300; sleep 1; }
# drag COMMAND...: presses on the text, does the rest (X: straight up or down) and lets go. Each at a place of its own:
# the clock of the pointer begins anew, and two presses at one place would count as a double click.
drag() {
  X=$((X + 12))
  local step steps=()
  for step; do [[ $step != X ]] || step=$X; steps+=("$step"); done
  pointer move "$X" "$Y" pause 200 press 272 pause 60 "${steps[@]}" release 272
}

failed=0
# copied NAME FROM TO: the drag before took whole lines one after the other, from line FROM or before to TO or after.
copied() {
  sleep 0.5 # the last answer
  run grim "$OUT/$1.png"
  run wl-copy --clear
  action edit.copy
  sleep 0.5
  run timeout 5 wl-paste -n > "$OUT/$1.txt" 2> /dev/null || true
  if python3 -I - "$OUT/$1.txt" "$2" "$3" <<'PY'
import re, sys
lines = [int(n) for n in re.findall(r"Line(\d{3})", open(sys.argv[1]).read())]
print("lines", f"{lines[0]} to {lines[-1]}" if lines else "none")
in_order = lines == list(range(lines[0], lines[0] + len(lines))) if lines else False
sys.exit(not (in_order and lines[0] <= int(sys.argv[2]) and lines[-1] >= int(sys.argv[3])))
PY
  then echo "ok $1"; else echo "FAIL: $1"; failed=1; fi
}

run env DBUS_SESSION_BUS_ADDRESS="$BUS" ANDROMEDA_PREVIEW_HELPER="$PREVIEW_HELPER" ANDROMEDA_LOG_LEVEL=debug \
  "$VIEWER" "$FILE" > "$OUT/viewer.log" 2>&1 &
wait_for "no Viewer window" mapped
wait_for "page 1 was not rendered" logged "shown pdf page 1"
sleep 1
W=$(win)
# On the text, right of the sidebar.
X=$(jq '.x + (.w * 0.6 | floor)' <<< "$W")
Y=$(jq '.y + (.h * 0.4 | floor)' <<< "$W")
TOP=$(jq '.y + 4' <<< "$W")
END=$(jq '.y + .h - 3' <<< "$W")
scroll() { local i; for ((i = 0; i < $1; ++i)); do echo axis vertical "$2" pause 30; done; }

# The pointer rests while two fingers scroll, past the end of page 1.
drag move X $((Y + 20)) pause 60 $(scroll 40 40) axis-stop vertical pause 400
copied 1-scroll 39 42
# The same with a wheel, back up. The notches come at a hand's pace.
drag move X $((Y - 20)) pause 60 \
  $(for i in {1..40}; do echo notch -1 pause 40; done) pause 600
copied 2-wheel 38 41
home
# Held still at the lower edge of the window.
drag move X $((Y + 40)) pause 60 move X "$END" pause 4000
copied 3-lower-edge 39 42
# Up from there, held at the upper edge.
drag move X $((Y - 40)) pause 60 move X "$TOP" pause 5000
copied 4-upper-edge 38 41

# Down and to the left on one page: from the press to the pointer, not from the left corner of the box around both.
home
drag move X $((Y + 40)) pause 60 move $((X - 188)) $((Y + 90)) pause 200
sleep 0.5
action edit.copy
sleep 0.5
run timeout 5 wl-paste -n > "$OUT/5-down-left.txt" 2> /dev/null || true
if awk 'NR == 1 { first = length($0) } { last = length($0) } END { exit !(NR >= 3 && first > 0 && first < 40 && last < 40) }' "$OUT/5-down-left.txt"
then echo "ok 5-down-left"; else echo "FAIL: 5-down-left"; failed=1; fi

action tool.mark
sleep 1
drag move X $((Y + 40)) pause 60 move X "$END" pause 3000
if poll_for 5 logged "annotated page 1 kind 1" && poll_for 5 logged "annotated page 2 kind 1"; then echo "ok 6-mark"
else echo "FAIL: the words of two pages were not marked on both"; failed=1; fi
sleep 0.5
run grim "$OUT/6-mark.png"
action tool.read
sleep 0.5

action view.text
wait_for "the text did not show" logged "the text fits the window"
home
text_there() { action edit.select-all; action edit.copy; sleep 0.3; run timeout 5 wl-paste -n 2> /dev/null | grep -q Line001; }
wait_for "the first page's text did not come" text_there
drag move X $((Y + 20)) pause 60 $(scroll 40 40) axis-stop vertical pause 400
copied 7-text-scroll 39 42
home
drag move X $((Y + 40)) pause 60 move X "$END" pause 4000
copied 8-text-lower-edge 30 42
((failed == 0)) || exit 1
echo "PASS a selection goes on while the document scrolls, over the pages and in the text that fits the window"
