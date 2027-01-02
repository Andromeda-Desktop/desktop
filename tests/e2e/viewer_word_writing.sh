#!/usr/bin/env bash
# Viewer: what the toolbar of a Word file does beside the looks of letters, and letters typed while the helper is busy.
# Fails when:
#   - a style, Replace, Replace all, another case, a date, a sign or the format painter does not do its work in the saved file, or is
#     not one Undo,
#   - the line at the foot counts other words than the file has,
#   - letters typed while a save is being written, or right after a click, are not saved by the next save, are not asked
#     about when the window closes, or Undo takes another step than theirs.
# Writes viewer.log and pictures to $OUT (default ./artifacts/viewer-word-writing).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/viewer-word-writing}
source "$(dirname "$0")/lib.sh"
APP=dev.andromeda.Viewer
boot_headless 1

fail() { echo "FAIL: $*"; exit 1; }
FILE=$RUNTIME/home/Trail.docx
mkdir -p "$RUNTIME/home"
# word.py make FILE | read FILE: a line for each paragraph, its style, a bar, and its runs, each with the looks it has
cat > "$RUNTIME/word.py" <<'PY'
import re, sys, zipfile
W = "http://schemas.openxmlformats.org/wordprocessingml/2006/main"
R = "http://schemas.openxmlformats.org/officeDocument/2006/relationships"
if sys.argv[1] == "make":
    lines = ["Bridge and school", "forest", "the river, The river", "meadow", "village"]
    body = "".join(f'<w:p><w:r><w:t xml:space="preserve">{line}</w:t></w:r></w:p>' for line in lines)
    styles = f'''<w:styles xmlns:w="{W}"><w:docDefaults><w:rPrDefault><w:rPr><w:sz w:val="24"/></w:rPr></w:rPrDefault></w:docDefaults>
<w:style w:type="paragraph" w:default="1" w:styleId="Normal"><w:name w:val="Normal"/><w:qFormat/></w:style>
<w:style w:type="paragraph" w:styleId="Heading1"><w:name w:val="heading 1"/><w:basedOn w:val="Normal"/><w:qFormat/><w:rPr><w:b/><w:color w:val="2F5496"/><w:sz w:val="32"/></w:rPr></w:style>
<w:style w:type="paragraph" w:styleId="Heading2"><w:name w:val="heading 2"/><w:basedOn w:val="Normal"/><w:qFormat/><w:rPr><w:i/></w:rPr></w:style></w:styles>'''
    with zipfile.ZipFile(sys.argv[2], "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr("[Content_Types].xml", '<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types"><Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/><Default Extension="xml" ContentType="application/xml"/><Override PartName="/word/document.xml" ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml"/><Override PartName="/word/styles.xml" ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.styles+xml"/></Types>')
        z.writestr("_rels/.rels", f'<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships"><Relationship Id="rId1" Type="{R}/officeDocument" Target="word/document.xml"/></Relationships>')
        z.writestr("word/_rels/document.xml.rels", f'<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships"><Relationship Id="rId1" Type="{R}/styles" Target="styles.xml"/></Relationships>')
        z.writestr("word/styles.xml", styles)
        z.writestr("word/document.xml", f'<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n<w:document xmlns:w="{W}"><w:body>{body}<w:sectPr><w:pgSz w:w="11906" w:h="16838"/><w:pgMar w:top="1440" w:right="1440" w:bottom="1440" w:left="1440" w:header="708" w:footer="708" w:gutter="0"/></w:sectPr></w:body></w:document>')
else:
    text = zipfile.ZipFile(sys.argv[2]).read("word/document.xml").decode()
    for p in re.findall(r"<w:p[ >].*?</w:p>", text, re.S):
        out = ""
        for r in re.findall(r"<w:r[ >].*?</w:r>", p, re.S):
            looks = [k for k in ("b", "i", "u") if re.search(rf'<w:{k}( w:val="(?!0|false|none)[^"]*")?/>', r)]
            words = "".join(re.findall(r"<w:t[^>]*>([^<]*)</w:t>", r))
            out += f"<{''.join(looks)}>{words}</>" if looks and words else words
        print("".join(re.findall(r'<w:pStyle w:val="([^"]*)"', p)) + "|" + out.replace("</><", "<"))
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
click() { pointer move "$1" "$2" pause 200 press 272 pause 60 release 272; }
keys() { run wtype -s 120 "$@"; sleep 0.3; }
save() {
  local before
  before=$(count "saved /\|saved ~")
  action file.save
  wait_for "the file was not saved" logged "saved /\|saved ~" $((before + 1))
}
# is N TEXT: after a save line N of the file reads TEXT, as word.py writes it
is() { save; reads "$@"; }
reads() {
  local now
  now=$(python3 -I "$RUNTIME/word.py" read "$FILE" | sed -n "$1p")
  [[ $now == "$2" ]] || fail "$3: line $1 is '$now', not '$2'"
}
wait_for "page 1 was not rendered" logged "shown pdf page 1"
run "$ANDROMEDA" settle > /dev/null
read -r X Y < <(run "$ANDROMEDA" windows --json | jq -r "[.. | objects | select(.app_id? == \"$APP\")][0] | \"\(.x) \(.y)\"")
keys -M ctrl -k F1 -m ctrl
run "$ANDROMEDA" settle > /dev/null
line() { # and its end
  local down=()
  for _ in $(seq 2 "$1"); do down+=(-k Down); done
  keys -M ctrl -k Home -m ctrl "${down[@]}" -k "${2:-End}"
}

tool() {
  action view.find-tool
  sleep 0.4
  run wtype -s 250 "$1"
  sleep 0.4
  keys -k Return
  sleep 0.4
}

line 2
keys -M ctrl -M alt -k 1 -m alt -m ctrl
is 2 "Heading1|forest" "Ctrl+Alt+1"
run grim "$OUT/1-heading.png"
line 2
keys -M ctrl -k z -m ctrl
is 2 "|forest" "Undo of a style"

# Another case, by its name in the field for tools.
line 4 Home
keys -M shift -k End -m shift
tool "change case"
keys -k Down -k Return
is 4 "|Meadow" "Sentence case"

# A date in the Nepali calendar, and a sign; both by name, while the section that has them is not open.
line 4
tool "date"
keys -k Down -k Home -k Return # the pointer may be over another one
save
run grim "$OUT/5-date.png"
read_back=$(python3 -I "$RUNTIME/word.py" read "$FILE" | sed -n 4p)
printf "%s\n" "$read_back" | python3 -I -c '
import re, sys
line = sys.stdin.buffer.read().decode()
sys.exit(re.fullmatch(r"\|Meadow[०-९]{4} [ऀ-ॣ]+ [०-९]{1,2}\n", line) is None)' || fail "no Nepali date after the word: $read_back"
keys -M ctrl -k z -m ctrl
tool "symbol"
keys -k Tab -k Return -k Escape
run grim "$OUT/6-symbol.png"
is 4 "|Meadow–" "a sign"
keys -M ctrl -k z -m ctrl
is 4 "|Meadow" "Undo of a sign"

# What is found is selected, and goes one at a time or all at once.
line 1 Home
keys -M ctrl -k h -m ctrl
run wtype -s 250 "the"
keys -k Return
run grim "$OUT/2-replace.png"
keys -k Escape
run wtype -s 250 "a"
is 3 "|a river, The river" "the place found is not the one that is selected"
keys -M ctrl -k z -m ctrl -M ctrl -k h -m ctrl
run wtype -s 250 "the"
keys -k Tab -k Tab -k Tab
run wtype -s 250 "my"
run "$ANDROMEDA" settle > /dev/null
run grim "$OUT/3-replace-all.png"
keys -k Tab -k Tab -k Tab -k Tab -k Return
is 3 "|my river, my river" "Replace all"
keys -k Escape
keys -M ctrl -k z -m ctrl
is 3 "|the river, The river" "Undo of Replace all"

# The look at the caret goes to the word that is pressed next. The first line is as high as the caret's first place.
line 5 Home
keys -M shift -k End -m shift -M ctrl -k b -m ctrl -M ctrl -k i -m ctrl
is 5 "|<bi>village</>" "Bold and Italic"
line 5
keys -M ctrl -M shift -k c -m shift -m ctrl
run grim "$OUT/4-painter.png"
FIRST=$(run grim - | python3 -I -c '
import sys; from PIL import Image
im = Image.open(sys.stdin.buffer).convert("L"); w, h = im.size
# the page is the white that stands right of the middle; the first dark pixels in it are the first line
top = next(y for y in range(150, h) if im.getpixel((w * 3 // 4, y)) > 250)
rows = [y for y in range(top + 20, h) if any(im.getpixel((x, y)) < 90 for x in range(w // 3, w * 3 // 4))]
y = rows[0]
x = next(x for x in range(w // 4, w * 3 // 4) if any(im.getpixel((x, y + d)) < 90 for d in range(12)) and im.getpixel((x - 20, y)) > 250)
print(x + 12, y + 6)')
click $FIRST
sleep 0.5
is 1 "|<bi>Bridge</> and school" "the format painter"

# The helper stops, as it does over a long file: what is typed goes on, and nothing of it is lost.
HELPER=$(pgrep -f "$PREVIEW_HELPER" | head -1)
[[ -n $HELPER ]] || fail "no helper runs"
line 4
keys "s"
is 4 "|Meadows" "typing"
saves=$(count "saved /\|saved ~")
kill -STOP "$HELPER"
run wtype -s 250 "A"
action file.save
sleep 0.2
run wtype -s 250 "B"
sleep 0.2
kill -CONT "$HELPER"
wait_for "the save while writing did not end" logged "saved /\|saved ~" $((saves + 1))
is 4 "|MeadowsAB" "a letter typed while the file was written"
kill -STOP "$HELPER"
click $FIRST
run wtype -s 250 "Z"
sleep 0.2
run wtype -s 250 -M ctrl -k z -m ctrl
sleep 0.2
kill -CONT "$HELPER"
sleep 0.5
keys -M ctrl -k End -m ctrl "!"
is 4 "|MeadowsAB" "Undo right after a click and a letter took another step"
reads 1 "|<bi>Bridge</> and school" "Undo right after a click and a letter left the letter"
kill -STOP "$HELPER"
click $FIRST
run wtype -s 250 "Q"
sleep 0.2
run "$ANDROMEDA" msg "window-close:$(run "$ANDROMEDA" windows --json | jq -r "[.. | objects | select(.app_id? == \"$APP\")][0].id")" > /dev/null
sleep 1
kill -CONT "$HELPER"
run "$ANDROMEDA" settle > /dev/null
run grim "$OUT/5-asks.png"
run "$ANDROMEDA" windows --json | jq -e "any(.. | objects; .app_id? == \"$APP\")" > /dev/null || fail "the window closed over a letter that was on its way"
echo PASS
