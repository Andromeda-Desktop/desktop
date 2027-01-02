#!/usr/bin/env bash
# Viewer: the bar of a Word file says how the words at the caret look, and each of its tools changes them in the file.
# Fails when:
#   - what is typed before any press does not go to the start of the file,
#   - Bold, Italic, Underline, the size, the font, a color, the highlighter or the alignment does not reach the saved file,
#   - the bar does not show what the caret stands in, or what is beside the tools moves as it goes through the text,
#   - the keys do not go on to the text after a tool, or Ctrl+R turns the page and not the paragraph to the right,
#   - Cut in the menu of the text does not take the words out.
# Writes viewer.log and the pictures 1-open.png, 2-colors.png, 3-fonts.png and 4-done.png to $OUT (default ./artifacts/viewer-word-bar).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/viewer-word-bar}
source "$(dirname "$0")/lib.sh"
APP=dev.andromeda.Viewer
boot_headless 1

fail() { echo "FAIL: $*"; exit 1; }
FILE=$RUNTIME/home/Trail.docx
mkdir -p "$RUNTIME/home"
# word.py make FILE | look WORD FILE: the properties of its run and of its paragraph
cat > "$RUNTIME/word.py" <<'PY'
import re, sys, zipfile
W = "http://schemas.openxmlformats.org/wordprocessingml/2006/main"
R = "http://schemas.openxmlformats.org/officeDocument/2006/relationships"
if sys.argv[1] == "make":
    lines = ["Bridge", "Forest and river", "Meadow", "School", "Village", "Temple", "Quarry"]
    body = "".join(f'<w:p><w:r><w:t xml:space="preserve">{line}</w:t></w:r></w:p>' for line in lines)
    with zipfile.ZipFile(sys.argv[2], "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr("[Content_Types].xml", '<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types"><Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/><Default Extension="xml" ContentType="application/xml"/><Override PartName="/word/document.xml" ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml"/></Types>')
        z.writestr("_rels/.rels", f'<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships"><Relationship Id="rId1" Type="{R}/officeDocument" Target="word/document.xml"/></Relationships>')
        z.writestr("word/document.xml", f'<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n<w:document xmlns:w="{W}"><w:body>{body}<w:sectPr><w:pgSz w:w="11906" w:h="16838"/><w:pgMar w:top="1440" w:right="1440" w:bottom="1440" w:left="1440" w:header="708" w:footer="708" w:gutter="0"/></w:sectPr></w:body></w:document>')
else:
    text = zipfile.ZipFile(sys.argv[3]).read("word/document.xml").decode()
    for p in re.findall(r"<w:p[ >].*?</w:p>", text, re.S):
        for r in re.findall(r"<w:r[ >].*?</w:r>", p, re.S):
            if re.search(rf"<w:t[^>]*>[^<]*{sys.argv[2]}", r):
                print(" ".join("".join(re.findall(rf"<w:{k}>.*?</w:{k}>", where, re.S)[:1]) for k, where in (("rPr", r), ("pPr", p))))
PY
python3 -I "$RUNTIME/word.py" make "$FILE"

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
WAIT_S=10
spawn env DBUS_SESSION_BUS_ADDRESS="$BUS" ANDROMEDA_PREVIEW_HELPER="$PREVIEW_HELPER" ANDROMEDA_LOG_LEVEL=debug MALLOC_PERTURB_=165 \
  "$VIEWER" "$FILE" > "$OUT/viewer.log" 2>&1
count() { grep -c "$1" "$OUT/viewer.log" || true; }
logged() { (($(count "$1") >= ${2:-1})); }
action() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Viewer -m org.freedesktop.Application.ActivateAction "$1" "[]" '{}' > /dev/null
}
pointer() { run "$ROOT/compositor/build-debug/tests/pointer-client" 1280 720 "$@" > /dev/null; }
click() { pointer move "$1" "$2" pause 200 press "${3:-272}" pause 60 release "${3:-272}"; }
keys() { run wtype -s 200 "$@"; sleep 0.3; }
save() {
  local before
  before=$(count "saved /\|saved ~")
  action file.save
  wait_for "the file was not saved" logged "saved /\|saved ~" $((before + 1))
}
# says WORD PATTERN: after a save the look of WORD holds PATTERN
says() {
  save
  local look
  look=$(python3 -I "$RUNTIME/word.py" look "$1" "$FILE")
  grep -qE "$2" <<< "$look" || fail "$3: $1 has '$look'"
}
wait_for "page 1 was not rendered" logged "shown pdf page 1"
run "$ANDROMEDA" settle > /dev/null
read -r X Y W H < <(run "$ANDROMEDA" windows --json | jq -r "[.. | objects | select(.app_id? == \"$APP\")][0] | \"\(.x) \(.y) \(.w) \(.h)\"")
BAR=$((Y + H - 46)) # its middle
# The middle of the button that has the accent, nothing when there is none.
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
some() { [[ -n $(held) ]]; }

keys "My "
run grim "$OUT/1-open.png"
says "My Bridge" "." "what was typed did not go to the start of the file"

# A line, chosen with the keys: line N of the file.
line() {
  local down=()
  for _ in $(seq 2 "$1"); do down+=(-k Down); done
  keys -M ctrl -k Home -m ctrl "${down[@]}" -M shift -k End -m shift
}
line 1
keys -M ctrl -k b -m ctrl
wait_for "Bold does not show on the bar" some
BOLD=$(held)
PAGE="$((BOLD + 215)),$((BAR - 8)) 200x16" # the page and the zoom
run grim -g "$PAGE" "$RUNTIME/page-1.png"
says Bridge "<w:b/>" "Ctrl+B"
keys -k Down
wait_for "the bar says bold where nothing is" none
run "$ANDROMEDA" settle > /dev/null
run grim -g "$PAGE" "$RUNTIME/page-2.png"
cmp -s "$RUNTIME/page-1.png" "$RUNTIME/page-2.png" || fail "the page and the zoom moved as the caret did"
keys -k Up
wait_for "the bar does not say that these words are bold" some

line 2
click "$BOLD" "$BAR"
click $((BOLD + 36)) "$BAR"
click $((BOLD + 72)) "$BAR"
says Forest "<w:b/>.*<w:i/>.*<w:u w:val=\"single\"/>" "Bold, Italic and Underline on the bar"
keys "River" # the keys are with the text again, and the words have the look of those they replace
says River "<w:b/>.*<w:i/>" "typing over the words"

line 3
click $((BOLD - 62)) "$BAR"
keys -M ctrl -k a -m ctrl "20.5" -k Return
says Meadow '<w:sz w:val="41"/>' "the size"
click $((BOLD + 178)) "$BAR"
sleep 0.5
keys -k Down -k Down -k Return
says Meadow '<w:jc w:val="center"/>' "Centered"
keys -M ctrl -k r -m ctrl
says Meadow '<w:jc w:val="(right|end)"/>' "Ctrl+R"

# A press on the dot of that color, in the panel of colors: red, green and blue as they are in the picture.
dot() {
  click $((BOLD + 130)) "$BAR"
  sleep 0.6
  run "$ANDROMEDA" settle > /dev/null
  run grim "$OUT/2-colors.png"
  local at
  at=$(python3 -I - "$OUT/2-colors.png" "$BOLD" "$1" "$2" "$3" <<'PY'
import sys
from PIL import Image
image = Image.open(sys.argv[1]).convert("RGB")
left, *color = map(int, sys.argv[2:])
found = [(x, y) for y in range(200, image.height - 60) for x in range(left - 110, min(image.width, left + 220)) if all(abs(a - b) < 14 for a, b in zip(image.getpixel((x, y)), color))]
if len(found) > 20:
    print(sum(x for x, _ in found) // len(found), sum(y for _, y in found) // len(found))
PY
)
  [[ -n $at ]] || fail "no dot of the color $* in the panel"
  # shellcheck disable=SC2086
  click $at
  sleep 0.3
}
line 4
dot 179 38 30
says School '<w:color w:val="B3261E"/>' "a color of the letters"
dot 255 255 0
says School '<w:highlight w:val="yellow"/>' "the highlighter"

line 5
click $((BOLD - 170)) "$BAR"
sleep 0.8
run wtype "noto sans"
sleep 0.5
run grim "$OUT/3-fonts.png"
keys -k Return
says Village '<w:rFonts [^>]*w:ascii="Noto Sans' "the font"

# The word under the pointer, out with the menu of the text: a double press on the line, which starts at the margin.
line 6
run "$ANDROMEDA" settle > /dev/null
run grim "$RUNTIME/chosen.png"
at=$(python3 -I - "$RUNTIME/chosen.png" "$X" <<'PY'
import sys
from PIL import Image
image = Image.open(sys.argv[1]).convert("RGB")
found = [(x, y) for y in range(80, image.height - 90) for x in range(int(sys.argv[2]) + 260, image.width) for r, g, b in [image.getpixel((x, y))] if 190 < r < 235 and 185 < g < 230 and b > 245]
print(sum(x for x, _ in found) // len(found), sum(y for _, y in found) // len(found))
PY
) || fail "no words are chosen on the page"
# shellcheck disable=SC2086
click $at 273
sleep 0.5
keys -k Down -k Return
sleep 0.3
save
[[ -z $(python3 -I "$RUNTIME/word.py" look Temple "$FILE") ]] || fail "Cut left the words where they were"
run grim "$OUT/4-done.png"

# In less than half the screen the bar has fewer buttons, and the caret still goes through the text: freed memory is filled, so that
# a button that is gone is not written to unseen.
run "$ANDROMEDA" msg window-toggle-floating > /dev/null
sleep 0.5
run "$ANDROMEDA" msg window-snap:left > /dev/null
run "$ANDROMEDA" settle > /dev/null
sleep 0.5
pointer move 639 300 pause 150 press 272 pause 80 move 560 300 pause 60 move 480 300 pause 80 release 272
sleep 1
for _ in 1 2 3; do keys -k Up; done
sleep 0.5
run grim "$OUT/5-narrow.png"
(($(run "$ANDROMEDA" windows --json | jq "[.. | objects | select(.app_id? == \"$APP\")][0].w // 9999") <= 520)) ||
  fail "the window is gone, or is not narrow"
echo PASS
