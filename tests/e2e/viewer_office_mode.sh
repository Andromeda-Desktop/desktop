#!/usr/bin/env bash
# Viewer: Office mode, every tool of a Word file in a bar as wide as the window, and back.
# Fails when:
#   - going to it or back moves the line in view, puts the caret elsewhere or breaks the one Undo,
#   - a tool in it does not do its work in the saved file, or does not say how the words at the caret look,
#   - the file does not open again the way it was left, or another file does not open calm.
# Writes viewer.log and pictures to $OUT (default ./artifacts/viewer-office-mode).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/viewer-office-mode}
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
ROW=($((Y + 66)) $((Y + 99)) $((Y + 136))) # the middle of the names of the sections and of the two rows of tools
run "$ANDROMEDA" settle > /dev/null

keys "My "
says "My Bridge" "." "what was typed did not go to the start of the file"
# The lines under the one that is written in.
part() {
  run "$ANDROMEDA" settle > /dev/null
  run grim -g "$((X + 300)),$((Y + 220)) $((W - 340))x$((H - 320))" "$1"
}
same() { part "$RUNTIME/now.png" && cmp -s "$RUNTIME/calm.png" "$RUNTIME/now.png"; }
part "$RUNTIME/calm.png"
run grim "$OUT/1-calm.png"
keys -M ctrl -k F1 -m ctrl
wait_for "the page moved on the way to Office mode" same
run grim "$OUT/2-office.png"
cmp -s "$OUT/1-calm.png" "$OUT/2-office.png" && fail "Ctrl+F1 does not bring the tools"
keys "old "
says "My old Bridge" "." "the caret is elsewhere in Office mode"
keys -M ctrl -k F1 -m ctrl
wait_for "the page moved on the way back" same
run grim "$RUNTIME/back.png"
undo=()
for _ in {1..8}; do undo+=(-M ctrl -k z -m ctrl); done
keys "${undo[@]}"
save
[[ -z $(python3 -I "$RUNTIME/word.py" look "My" "$FILE") ]] || fail "Undo did not take back what was typed in both modes"
keys -M ctrl -k F1 -m ctrl
# The middle of the button with this sign: how far right of the window's edge, and in which of the two rows.
press() { click $((X + $1)) "${ROW[$2]}"; }
line() {
  local down=()
  for _ in $(seq 2 "$1"); do down+=(-k Down); done
  keys -M ctrl -k Home -m ctrl "${down[@]}" -M shift -k End -m shift
}

line 2
press 149 2
press 257 2
says Forest "<w:b/>.*<w:strike/>" "Bold and Strikethrough"
lit() { # X ROW: the button there is tinted
  run "$ANDROMEDA" settle > /dev/null
  run grim -g "$((X + $1 - 13)),$((ROW[$2] - 13)) 4x4" "$RUNTIME/lit.png"
  python3 -I -c 'import sys; from PIL import Image; r, g, b = Image.open(sys.argv[1]).convert("RGB").getpixel((1, 1)); sys.exit(b - g < 15)' "$RUNTIME/lit.png"
}
wait_for "Bold does not show that it is on" lit 149 2
keys -k Down
dark() { ! lit "$@"; }
wait_for "Bold shows on a line without it" dark 149 2

line 3
press 395 1 # from 12 points to 14
says Meadow '<w:sz w:val="28"/>' "Larger"
press 588 2
says Meadow '<w:jc w:val="center"/>' "Centered"
press 624 1
sleep 0.5
keys -k Down -k Down -k Down -k Return
says Meadow '<w:spacing [^>]*w:line="360"' "a line and a half"
line 2
press 503 1
says Forest "^( |<w:rPr></w:rPr>)*(<w:pPr>.*)?$" "Clear formatting"
# By what people call it, in Nepali too. Its key, Alt+Q, closes the window here: the compositor of a test has Alt for Super.
by_name() {
  action view.find-tool
  sleep 0.4
  run wtype -s 60 "$1"
  sleep 0.4
  run grim "$OUT/3-find.png"
  keys -k Return
}
line 4
by_name "मोटो"
says School "<w:b/>" "Bold by its Nepali name"
by_name "justify"
says School '<w:jc w:val="both"/>' "Justified by another name"

line 5
keys -k Home
press 110 0 # Insert
press 780 1
wait_for "Page break made no second page" logged "pdf 2 pages\|2 pages"
run grim "$OUT/3-tools.png"
save

# It opens the way it was left; another file opens calm.
start() {
  action app.quit
  sleep 1
  spawn env DBUS_SESSION_BUS_ADDRESS="$BUS" ANDROMEDA_PREVIEW_HELPER="$PREVIEW_HELPER" ANDROMEDA_LOG_LEVEL=debug "$VIEWER" "$1" > "$OUT/$2.log" 2>&1
  shown() { grep -q "shown pdf page 1" "$OUT/$1.log"; }
  wait_for "the file was not shown again" shown "$2"
  run "$ANDROMEDA" settle > /dev/null
  sleep 0.5
}
cp "$FILE" "$RUNTIME/home/Other.docx"
start "$FILE" again
run grim "$OUT/4-again.png"
lit 588 2 || lit 552 2 || fail "the file does not open in Office mode, where it was left"
start "$RUNTIME/home/Other.docx" other
run grim "$OUT/5-other.png"
! lit 552 2 || fail "another file opens in Office mode"
echo PASS
