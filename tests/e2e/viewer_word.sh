#!/usr/bin/env bash
# Viewer: a Word file opens as it is, is written in, and is saved as the Word file it was.
# Fails when:
#   - it does not open on its own pages,
#   - what is typed is not in the saved file, or anything else in the file is not what it was, byte for byte,
#   - Undo down to the start and Save does not give the text back as it was,
#   - what was typed is lost when the process that holds the document dies,
#   - "Save a copy" writes the file itself, or a copy without the changes,
#   - a damaged Word file closes the Viewer.
# Writes viewer.log and the pictures 1-open.png, 2-typed.png and 3-damaged.png to $OUT (default ./artifacts/viewer-word).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/viewer-word}
source "$(dirname "$0")/lib.sh"
APP=dev.andromeda.Viewer
POINTER=${POINTER:-$ROOT/compositor/build-debug/tests/pointer-client}
boot_headless 1

fail() { echo "FAIL: $*"; exit 1; }
DOCS=$RUNTIME/home/docs
FILE=$DOCS/Letter.docx
mkdir -p "$DOCS"
# word.py make FILE | same A B | text FILE
cat > "$RUNTIME/word.py" <<'PY'
import re, struct, sys, zipfile
W = 'xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main" xmlns:x="urn:someone-else"'
R = "http://schemas.openxmlformats.org/officeDocument/2006/relationships"
def make(path):
    para = lambda text, more="": f'<w:p>{more}<w:r><w:t xml:space="preserve">{text}</w:t></w:r></w:p>'
    cell = lambda text: f'<w:tc><w:tcPr><w:tcW w:w="4000" w:type="dxa"/></w:tcPr>{para(text)}</w:tc>'
    body = (para("Dear Asha,") + para("The trail is open again.") + para("नेपाल सरकारको बजेट") + '<w:p x:mark="kept"><x:note>not ours</x:note><w:r><w:t>With a note.</w:t></w:r></w:p>'
            + f'<w:tbl><w:tblPr><w:tblW w:w="8000" w:type="dxa"/></w:tblPr><w:tblGrid><w:gridCol w:w="4000"/><w:gridCol w:w="4000"/></w:tblGrid><w:tr>{cell("Bridge")}{cell("Open")}</w:tr></w:tbl>'
            + '<w:p><w:r><w:br w:type="page"/></w:r></w:p>' + para("The second page.")
            + '<w:sectPr><w:pgSz w:w="11906" w:h="16838"/><w:pgMar w:top="1440" w:right="1440" w:bottom="1440" w:left="1440" w:header="708" w:footer="708" w:gutter="0"/></w:sectPr>')
    with zipfile.ZipFile(path, "w") as z:
        def add(name, text, how=zipfile.ZIP_DEFLATED, level=9): z.writestr(zipfile.ZipInfo(name, (2020, 2, 2, 2, 2, 2)), text, how, level)
        add("[Content_Types].xml", '<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types"><Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/><Default Extension="xml" ContentType="application/xml"/><Default Extension="bin" ContentType="application/octet-stream"/><Override PartName="/word/document.xml" ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml"/></Types>')
        add("_rels/.rels", f'<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships"><Relationship Id="rId1" Type="{R}/officeDocument" Target="word/document.xml"/></Relationships>')
        add("word/document.xml", f'<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n<w:document {W}><w:body>{body}</w:body></w:document>')
        add("word/someone/else.bin", bytes(range(256)) * 40, level=1)
        add("word/plain.bin", b"stored as it is", zipfile.ZIP_STORED)
def packed(path): # every part as it lies in the file
    data = open(path, "rb").read(); out = {}
    for i in zipfile.ZipFile(path).infolist():
        name, extra = struct.unpack("<HH", data[i.header_offset + 26:i.header_offset + 30]); at = i.header_offset + 30 + name + extra
        out[i.filename] = (i.compress_type, i.date_time, data[at:at + i.compress_size])
    return out
main = lambda path: zipfile.ZipFile(path).read("word/document.xml").decode()
what, path = sys.argv[1:3]
if what == "make":
    make(path)
elif what == "text":
    print("\n".join("".join(re.findall(r"<w:t[ >][^<]*|<w:t>[^<]*", p)).replace('<w:t xml:space="preserve">', "").replace("<w:t>", "") for p in main(path).split("</w:p>")))
elif what == "main":
    sys.stdout.write(main(path))
elif what == "others":
    a, b = packed(path), packed(sys.argv[3])
    assert list(a) == list(b), (list(a), list(b))
    print(*(n for n in a if a[n] != b[n]))
PY
word() { python3 -I "$RUNTIME/word.py" "$@"; }
word make "$FILE"
cp "$FILE" "$RUNTIME/was.docx"

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
mkdir -p "$RUNTIME/home/copies"
DBUS_SESSION_BUS_ADDRESS=$BUS python3 "$ROOT/tests/e2e/mock_save_portal.py" "$RUNTIME/home/copies" > "$OUT/portal.log" 2>&1 &
WAIT_S=10
wait_for "the mock portal did not start" grep -q ready "$OUT/portal.log"
spawn env DBUS_SESSION_BUS_ADDRESS="$BUS" ANDROMEDA_PREVIEW_HELPER="$PREVIEW_HELPER" ANDROMEDA_LOG_LEVEL=debug "$VIEWER" "$FILE" > "$OUT/viewer.log" 2>&1
VIEWER_PID=$!
count() { grep -c "$1" "$OUT/viewer.log" || true; }
logged() { (($(count "$1") >= ${2:-1})); }
action() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Viewer -m org.freedesktop.Application.ActivateAction "$1" "[]" '{}' > /dev/null
}
save() {
  local before
  before=$(count "saved /\|saved ~")
  action file.save
  wait_for "the file was not saved" logged "saved /\|saved ~" $((before + 1))
}
wait_for "the Word file did not open on its two pages" logged "opened pdf 2 pages"
wait_for "page 1 was not rendered" logged "shown pdf page 1"
run "$ANDROMEDA" settle > /dev/null
run grim "$OUT/1-open.png"
read -r X Y W H < <(run "$ANDROMEDA" windows --json | jq -r "[.. | objects | select(.app_id? == \"$APP\")][0] | \"\(.x) \(.y) \(.w) \(.h)\"")

# A press puts the caret there; from the start of the file, two lines on.
run "$POINTER" 1280 720 move $((X + W * 6 / 10)) $((Y + H / 2)) pause 200 press 272 pause 60 release 272 > /dev/null
sleep 0.3
run wtype -s 200 -M ctrl -k Home -m ctrl
run wtype -s 200 "Hello. "
run wtype -s 200 -k Down -k End
run wtype -s 200 " Come & see <it>."
wait_for "typing did not reach the document" logged "change 97"
sleep 0.5
run grim "$OUT/2-typed.png"
save
said=$(word text "$FILE")
grep -qx "Hello. Dear Asha," <<< "$said" || fail "the saved file says: $said"
grep -qxF "The trail is open again. Come &amp; see &lt;it&gt;." <<< "$said" || fail "the saved file says: $said"
grep -qF '<w:p x:mark="kept"><x:note>not ours</x:note>' <(word main "$FILE") || fail "what another program wrote in the text is gone"
[[ $(word others "$RUNTIME/was.docx" "$FILE") == word/document.xml ]] || fail "changed in the file: $(word others "$RUNTIME/was.docx" "$FILE")"

# A copy has the changes; the file waits for its own Save.
run wtype -s 200 " Soon."
sleep 0.4
before=$(sha256sum < "$FILE")
action file.save-copy
wait_for "no copy was saved" logged "copy saved"
copy=$(ls "$RUNTIME/home/copies"/*.docx)
grep -q "Soon\.$" <(word text "$copy") || fail "the copy does not have the changes: $(word text "$copy")"
[[ $(sha256sum < "$FILE") == "$before" ]] || fail "Save a copy wrote the file itself"

# The process that holds the document dies: it starts again with all that was typed, and what follows goes on from there.
helper=$(pgrep -P "$VIEWER_PID" -f andromeda-preview-helper | head -1)
[[ -n $helper ]] || fail "the document has no process of its own"
kill -KILL $(pgrep -P "$VIEWER_PID" -f andromeda-preview-helper)
run wtype -s 200 " Bring tea."
wait_for "the document was not opened again" logged "started again with"
sleep 0.5
save
grep -q "Soon\. Bring tea\.$" <(word text "$FILE") || fail "after the process died the file says: $(word text "$FILE")"

# Undo to the start, and the text is what it was.
keys=()
for _ in $(seq 60); do keys+=(-M ctrl -k z -m ctrl -s 20); done
run wtype -s 200 "${keys[@]}"
sleep 0.5
save
[[ $(word main "$FILE") == "$(word main "$RUNTIME/was.docx")" ]] || fail "after Undo the text is: $(word text "$FILE")"

head -c 700 "$RUNTIME/was.docx" > "$DOCS/Damaged.docx"
run env DBUS_SESSION_BUS_ADDRESS="$BUS" ANDROMEDA_PREVIEW_HELPER="$PREVIEW_HELPER" "$VIEWER" "$DOCS/Damaged.docx" > /dev/null 2>&1
sleep 1
run grim "$OUT/3-damaged.png"
kill -0 "$VIEWER_PID" 2> /dev/null || fail "a damaged file closed the Viewer"
echo "PASS a Word file opens, is written in and is saved with all else in it as it was"
