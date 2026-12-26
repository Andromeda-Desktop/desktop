#!/usr/bin/env bash
# Viewer: words typed on a page look like the text around them.
# Fails when:
#   - the words do not take the size and the colour of the nearest line,
#   - words with Nepali letters do not go into the file,
#   - pressing them again does not open them, or a change makes a second mark,
#   - they are not in the saved file.
# Writes viewer-*.log and the pictures 1-typing.png and 2-typed.png to $OUT (default ./artifacts/viewer-type).
set -euo pipefail
export LC_ALL=C.UTF-8 # wtype reads its words in this charset
OUT=${OUT:-$(pwd)/artifacts/viewer-type}
source "$(dirname "$0")/lib.sh"
VIEWER=${VIEWER:-$ROOT/apps/viewer/build/andromeda-viewer}
PREVIEW_HELPER=${PREVIEW_HELPER:-$ROOT/apps/viewer/build/subprojects/andromeda-preview/andromeda-preview-helper}
APP=dev.andromeda.Viewer
boot_headless 1

fail() { echo "FAIL: $*"; exit 1; }
FILE=$RUNTIME/home/docs/Letter.pdf
mkdir -p "$(dirname "$FILE")"
python3 -I - "$FILE" <<'PY'
import cairo, sys
s = cairo.PDFSurface(sys.argv[1], 595, 842)
c = cairo.Context(s)
c.select_font_face("serif")
c.set_font_size(30); c.move_to(72, 90); c.show_text("Rent")
c.set_font_size(15); c.set_source_rgb(0x1a / 255, 0x3a / 255, 0x8f / 255)
for i in range(33):
    c.move_to(72, 130 + i * 21); c.show_text("Paid on the first day of")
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
# A point beside the text, right of the sidebar and past the middle of the window.
spot() { local w; w=$(win); X=$(jq '.x + (.w * 0.6 | floor)' <<< "$w"); Y=$(jq '.y + (.h * 0.4 | floor)' <<< "$w"); }
newest() { [[ $(grep -o "page 1 has [0-9]* marks" "$OUT/viewer-$1.log" | tail -1) == "page 1 has $2 marks" ]]; }

start first
wait_for "the file has marks before any was made" newest first 0
action tool.sign
sleep 0.5
spot
pointer move "$X" "$Y" pause 200 press 272 pause 60 release 272
wait_for "the words do not look like the line beside them" logged first "words on page 1 are 15 pt in #1a3a8f$"
sleep 0.3
run wtype -s 100 "Magh माघ"
sleep 0.4
run grim "$OUT/1-typing.png"
run wtype -k Escape
wait_for "the words are not in the file" newest first 1
sleep 0.5
run grim "$OUT/2-typed.png"
pointer move $((X + 12)) "$Y" pause 200 press 272 pause 60 release 272 pause 80 press 272 pause 60 release 272
sleep 0.6
run wtype -s 100 "Falgun" -k Escape
wait_for "the changed words are not in the file" logged first "change 35 "
sleep 0.5
newest first 1 || fail "a change of the words made another mark"
action file.save
wait_for "the file was not saved" logged first "saved "
action window.close
wait_for "the window did not close" unmapped

start second
wait_for "the saved file does not hold the words" newest second 1
echo "PASS typed words look like the text around them and are saved"
