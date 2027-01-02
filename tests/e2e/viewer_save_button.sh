#!/usr/bin/env bash
# Viewer: saving, taking back and sharing each have their own button in the caption, whatever tool is in hand.
# Fails when:
#   - Save has the accent before anything was changed, or has none after a highlight, or keeps it once the file is saved,
#   - a press on Save does not save, or the button beside it does not open "Save a copy",
#   - a press on Undo or Redo does nothing while reading,
#   - Share writes the file, mails the file without its changes, or a copy of a file that has none.
# Writes viewer.log and the pictures 1-changed.png, 2-saved.png and 3-copy.png to $OUT (default ./artifacts/viewer-save-button).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/viewer-save-button}
source "$(dirname "$0")/lib.sh"
APP=dev.andromeda.Viewer
boot_headless 1

fail() { echo "FAIL: $*"; exit 1; }
FILE=$RUNTIME/home/Trail.pdf
MAIL=$RUNTIME/mail
mkdir -p "$RUNTIME/home" "$RUNTIME/bin"
printf '#!/bin/sh\nprintf "%%s\\n" "$@" > "%s"\n' "$MAIL" > "$RUNTIME/bin/xdg-email"
chmod +x "$RUNTIME/bin/xdg-email"
python3 -I - "$FILE" <<'PY'
import cairo, sys
s = cairo.PDFSurface(sys.argv[1], 595, 842)
c = cairo.Context(s)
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
WAIT_S=10
# DESK_FILES_GEOMETRY: the header logs where its parts stand.
spawn env DBUS_SESSION_BUS_ADDRESS="$BUS" ANDROMEDA_PREVIEW_HELPER="$PREVIEW_HELPER" ANDROMEDA_LOG_LEVEL=debug DESK_FILES_GEOMETRY=1 \
  PATH="$RUNTIME/bin:$PATH" "$VIEWER" "$FILE" > "$OUT/viewer.log" 2>&1
count() { grep -c "$1" "$OUT/viewer.log" || true; }
logged() { (($(count "$1") >= ${2:-1})); }
action() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Viewer -m org.freedesktop.Application.ActivateAction "$1" "[]" '{}' > /dev/null
}
pointer() { run "$ROOT/compositor/build-debug/tests/pointer-client" 1280 720 "$@" > /dev/null; }
marks() { [[ $(grep -o "page 1 has [0-9]* marks" "$OUT/viewer.log" | tail -1) == "page 1 has $1 marks" ]]; }
sum() { sha256sum < "$1"; }
wait_for "page 1 was not rendered" logged "shown pdf page 1"
run "$ANDROMEDA" settle > /dev/null
read -r X Y W H < <(run "$ANDROMEDA" windows --json | jq -r "[.. | objects | select(.app_id? == \"$APP\")][0] | \"\(.x) \(.y) \(.w) \(.h)\"")
# The first and the last column of the caption that have much of the accent, from the left edge of the display; nothing without any.
accent() {
  run "$ANDROMEDA" settle > /dev/null
  run grim -g "$X,$Y ${W}x46" "$RUNTIME/caption.png"
  python3 -I - "$RUNTIME/caption.png" "$X" "$W" <<'PY'
import sys
from PIL import Image
image = Image.open(sys.argv[1]).convert("RGB")
def is_accent(p):
    return p[2] > 180 and p[2] - p[0] > 90 and p[2] - p[1] > 90
# Right of the sidebar, whose picked page has the accent too.
found = [x for x in range(image.width // 2, image.width) if sum(is_accent(image.getpixel((x, y))) for y in range(image.height)) > 12]
if found:
    scale = image.width / int(sys.argv[3])
    print(int(sys.argv[2]) + round(found[0] / scale), int(sys.argv[2]) + round(found[-1] / scale))
PY
}
quiet() { [[ -z $(accent) ]]; }
loud() { [[ -n $(accent) ]]; }
CAPTION=$((Y + 25))
click() { pointer move "$1" "$CAPTION" pause 200 press 272 pause 60 release 272; }

quiet || fail "Save has the accent in a file that nobody changed"
action tool.mark
sleep 0.5
pointer move $((X + W / 2)) $((Y + H * 45 / 100)) pause 200 press 272 pause 60 move $((X + W * 6 / 10)) $((Y + H * 45 / 100)) pause 60 \
  move $((X + W * 7 / 10)) $((Y + H * 45 / 100)) pause 60 release 272
wait_for "the page does not list the highlight" marks 1
action tool.read
wait_for "Save has no accent after a change" loud
run grim "$OUT/1-changed.png"

# Undo and Redo, while reading: the sidebar button, then the two of them.
margin=$(grep -o "surface-margin [0-9]*" "$OUT/viewer.log" | tail -1 | cut -d" " -f2)
read -r left wide < <(grep "geometry header-row" "$OUT/viewer.log" | tail -1 | grep -o "part1:[0-9]*:[0-9]*" | tr ':' ' ' | cut -d" " -f2-)
click $((X - margin + left + wide / 4))
wait_for "a press on Undo did not take the highlight back" marks 0
wait_for "Save keeps the accent once the change is taken back" quiet
click $((X - margin + left + wide * 3 / 4))
wait_for "a press on Redo did not bring the highlight back" marks 1
wait_for "Save has no accent after Redo" loud

# Shared with what is changed in it, and the file on the disk stays as it is.
before=$(sum "$FILE")
action file.share
sleep 0.8
run wtype -k Down -k Return # Email
wait_for "Share did not open a mail" test -s "$MAIL"
sent=$(sed -n 2p "$MAIL")
[[ $sent != "$FILE" && $(basename "$sent") == Trail.pdf ]] || fail "Share mailed $sent"
[[ $(sum "$FILE") == "$before" ]] || fail "Share wrote the file"
(($(stat -c %s "$sent") > $(stat -c %s "$FILE"))) || fail "the mailed file does not have the highlight"

read -r from to < <(accent)
click $((from + 20))
wait_for "a press on Save did not save" logged " saved /"
wait_for "Save keeps the accent once the file is saved" quiet
[[ $(sum "$FILE") != "$before" ]] || fail "the saved file is the one from before"
run grim "$OUT/2-saved.png"
rm "$MAIL"
action file.share
sleep 0.8
run wtype -k Down -k Return
wait_for "Share did not open a mail for the saved file" test -s "$MAIL"
[[ $(sed -n 2p "$MAIL") == "$FILE" ]] || fail "Share mailed a copy of a file without changes: $(sed -n 2p "$MAIL")"

click $((to - 12))
sleep 1.5
run grim "$OUT/3-copy.png"
python3 -I - "$OUT/3-copy.png" <<'PY' || fail "the button beside Save did not open the sheet of a copy"
import sys
from PIL import Image
image = Image.open(sys.argv[1]).convert("RGB")
# Its Save is as wide as the sheet.
wide = max(sum(p[2] > 180 and p[2] - p[0] > 90 and p[2] - p[1] > 90 for p in (image.getpixel((x, y)) for x in range(image.width))) for y in range(0, image.height, 4))
sys.exit(wide < 280)
PY
echo PASS
