#!/usr/bin/env bash
# Viewer: one bar with the tools, the page and the zoom, which stays as it is whatever tool is in hand.
# Fails when:
#   - a tool stands elsewhere, or the page and the zoom do, once another tool was taken up,
#   - a second press on a tool does not put it down,
#   - Highlight with words chosen does not mark them and go on reading, or the bar beside the words does not, or its Note opens no card,
#   - Hide takes the sidebar's pages away,
#   - a small page that is dragged in the sidebar does not move the page, or Undo does not bring it back.
# Writes viewer.log and the pictures 1-tool.png, 2-chosen.png, 3-hide.png, 4-moved.png and 5-note.png to $OUT (default ./artifacts/viewer-one-bar).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/viewer-one-bar}
source "$(dirname "$0")/lib.sh"
APP=dev.andromeda.Viewer
boot_headless 1

fail() { echo "FAIL: $*"; exit 1; }
FILE=$RUNTIME/home/Trail.pdf
mkdir -p "$RUNTIME/home"
python3 -I - "$FILE" <<'PY'
import cairo, sys
s = cairo.PDFSurface(sys.argv[1], 595, 842)
s.restrict_to_version(cairo.PDFVersion.VERSION_1_4) # its pages are not packed, and widths() reads them
c = cairo.Context(s)
for page, width in (("one", 595), ("two", 585), ("three", 575)):
    s.set_size(width, 842)
    c.set_font_size(15)
    for i in range(33):
        c.move_to(72, 130 + i * 21); c.show_text(f"Page {page}: the trail leaves the road at the stone arch, to the river.")
    c.show_page()
s.finish()
PY

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
WAIT_S=10
spawn env DBUS_SESSION_BUS_ADDRESS="$BUS" ANDROMEDA_PREVIEW_HELPER="$PREVIEW_HELPER" ANDROMEDA_LOG_LEVEL=debug \
  "$VIEWER" "$FILE" > "$OUT/viewer.log" 2>&1
count() { grep -c "$1" "$OUT/viewer.log" || true; }
logged() { (($(count "$1") >= ${2:-1})); }
action() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Viewer -m org.freedesktop.Application.ActivateAction "$1" "[]" '{}' > /dev/null
}
pointer() { run "$ROOT/compositor/build-debug/tests/pointer-client" 1280 720 "$@" > /dev/null; }
marks() { [[ $(grep -o "page 1 has [0-9]* marks" "$OUT/viewer.log" | tail -1) == "page 1 has $1 marks" ]]; }
wait_for "page 1 was not rendered" logged "shown pdf page 1"
action view.zoom-actual # Hide takes some of the width: a zoom that fits would change
run "$ANDROMEDA" settle > /dev/null
read -r X Y W H < <(run "$ANDROMEDA" windows --json | jq -r "[.. | objects | select(.app_id? == \"$APP\")][0] | \"\(.x) \(.y) \(.w) \(.h)\"")
BAR=$((Y + H - 46)) # its middle
# The middle of the button that has the accent, nothing when no tool is in hand.
held() {
  run "$ANDROMEDA" settle > /dev/null
  run grim -g "$X,$((BAR - 12)) ${W}x3" "$RUNTIME/bar.png"
  python3 -I - "$RUNTIME/bar.png" "$X" <<'PY'
import sys
from PIL import Image
image = Image.open(sys.argv[1]).convert("RGB")
found = [x for x in range(300, image.width) for p in [image.getpixel((x, 1))] if p[2] > 180 and p[2] - p[0] > 90 and p[2] - p[1] > 90]
if found:
    print(int(sys.argv[2]) + (found[0] + found[-1]) // 2)
PY
}
none() { [[ -z $(held) ]]; }
click() { pointer move "$1" "$2" pause 200 press 272 pause 60 release 272; }

declare -A at
for round in 1 2; do
  for tool in tool.edit mark.highlight mark.note mark.draw tool.sign tool.hide; do
    action "$tool"
    sleep 0.6
    x=$(held)
    [[ -n $x ]] || fail "no tool has the accent after $tool"
    [[ ${at[$tool]:-$x} == "$x" ]] || fail "$tool moved from ${at[$tool]} to $x"
    at[$tool]=$x
    [[ $round == 2 ]] || run grim -g "$((at[tool.edit] + 530)),$((BAR - 6)) 220x12" "$RUNTIME/page-$tool.png"
  done
done
run grim "$OUT/1-tool.png"
for tool in mark.highlight mark.note mark.draw tool.sign tool.hide; do
  cmp -s "$RUNTIME/page-tool.edit.png" "$RUNTIME/page-$tool.png" || fail "the page and the zoom moved with $tool"
done
# What it found is beside the pages, and the small pages are where they were.
run grim "$OUT/3-hide.png"
action mark.draw
sleep 0.6
run "$ANDROMEDA" settle > /dev/null
run grim "$RUNTIME/draw.png"
python3 -I - "$OUT/3-hide.png" "$RUNTIME/draw.png" "$((X + 4))" "$((Y + 4))" "$((Y + H - 4))" <<'PY' || fail "Hide changed the sidebar"
import sys
from PIL import Image
x, top, bottom = map(int, sys.argv[3:])
a, b = (Image.open(p).convert("RGB").crop((x, top, x + 225, bottom)) for p in sys.argv[1:3])
sys.exit(a.tobytes() != b.tobytes())
PY
action mark.highlight
sleep 0.5
click "${at[mark.highlight]}" "$BAR"
wait_for "a second press did not put the tool down" none

LINE=$((Y + H * 45 / 100))
choose() {
  pointer move $((X + W * 45 / 100)) "$1" pause 200 press 272 pause 60 move $((X + W * 55 / 100)) "$1" pause 60 move $((X + W * 6 / 10)) "$1" pause 60 release 272
  sleep 0.8
}
choose "$LINE"
run grim "$OUT/2-chosen.png"
click "${at[mark.highlight]}" "$BAR"
wait_for "Highlight did not mark the chosen words" marks 1
wait_for "marking chosen words took the tool up" none
# The green one of the colours on the bar beside the words.
choose $((LINE + 90))
run grim "$RUNTIME/chosen.png"
read -r gx gy < <(python3 -I - "$RUNTIME/chosen.png" "$LINE" <<'PY'
import sys
from PIL import Image
image = Image.open(sys.argv[1]).convert("RGB")
green = [(x, y) for y in range(int(sys.argv[2]), int(sys.argv[2]) + 90) for x in range(300, image.width) for r, g, b in [image.getpixel((x, y))] if g - r > 60 and g - b > 40]
if green:
    print(sum(x for x, _ in green) // len(green), sum(y for _, y in green) // len(green))
PY
) || fail "no colours beside the chosen words"
click "$gx" "$gy"
wait_for "a colour beside the chosen words did not mark them" marks 2

# Note is on that bar too: the words get a mark, and the card to write on opens.
choose $((LINE + 150))
click $((gx + 130)) $((gy + 60))
wait_for "Note beside the chosen words did not mark them" marks 3
wait_for "Note beside the chosen words opened no card" logged "page 1: mark [0-9]* says 0 bytes"
sleep 0.6
run wtype "Ask Priya"
run wtype -k Return
sleep 0.6
run grim "$OUT/5-note.png"
run wtype -k Escape
sleep 0.4

# The widths of its pages, in points.
widths() {
  python3 -I - "$1" <<'PY'
import re, sys
data = open(sys.argv[1], "rb").read().decode("latin-1")
objects = {int(m[1]): m[2] for m in re.finditer(r"(?:^|\n)(\d+) 0 obj\s*(.*?)\s*endobj", data, re.S)}
def pages(number):
    body = objects[number]
    kids = re.search(r"/Kids\s*\[(.*?)\]", body, re.S)
    if kids:
        return [p for kid in re.findall(r"(\d+) 0 R", kids[1]) for p in pages(int(kid))]
    return [re.search(r"/MediaBox\s*\[\s*0 0 (\d+)", body)[1] + ("*" if "/Rotate 90" in body else "")]
root = int(re.findall(r"/Root (\d+) 0 R", data)[-1])
print(*pages(int(re.search(r"/Pages (\d+) 0 R", objects[root])[1])))
PY
}
# The first page after the second one.
order() { action file.save; sleep 1; widths "$FILE" | xargs; }
[[ $(order) == "595 585 575" ]] || fail "the pages were: $(order)"
SIDE=$((X + 120))
pointer move "$SIDE" $((Y + 180)) pause 200 press 272 pause 150 move "$SIDE" $((Y + 200)) pause 100 move "$SIDE" $((Y + 300)) pause 100 move "$SIDE" $((Y + 400)) pause 300 release 272
wait_for "a small page was dragged and nothing moved" logged "the document has 3 pages now"
sleep 0.5
run grim "$OUT/4-moved.png"
[[ $(order) == "585 595 575" ]] || fail "after the drag the pages are: $(order)"
action edit.undo
wait_for "Undo did not move the page back" logged "the document has 3 pages now" 2
[[ $(order) == "595 585 575" ]] || fail "after Undo the pages are: $(order)"
echo PASS
