#!/usr/bin/env bash
# Viewer: words and a part of a page of a PDF get links, which are followed, changed and taken away.
# Fails when:
#   - Ctrl+K on selected words, or the Link tool, makes no link to the address, page or chapter that was typed,
#   - a click on a link does not go there,
#   - the link of another place is still there after it was changed, or one that was taken away is,
#   - the saved file has other links than the window.
# Writes viewer.log and the pictures 1-panel.png, 2-links.png and 3-gone-there.png to $OUT (default ./artifacts/viewer-links).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/viewer-links}
source "$(dirname "$0")/lib.sh"
VIEWER=${VIEWER:-$ROOT/apps/viewer/build/andromeda-viewer}
PREVIEW_HELPER=${PREVIEW_HELPER:-$ROOT/apps/viewer/build/subprojects/andromeda-preview/andromeda-preview-helper}
APP=dev.andromeda.Viewer
boot_headless 1

fail() { echo "FAIL: $*"; exit 1; }
FILE=$RUNTIME/home/Walks.pdf
mkdir -p "$RUNTIME/home"
python3 -I - "$FILE" <<'PY'
import sys
names = ["Before you go", "The river walk", "The hill walk"]
line = "Take water with you and tell somebody where you are going and when"
objects = ["<< /Type /Catalog /Pages 2 0 R >>",
           f"<< /Type /Pages /Count {len(names)} /Kids [{' '.join(f'{4 + 2 * i} 0 R' for i in range(len(names)))}] >>",
           "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding >>"]
for i, name in enumerate(names):
    text = f"BT /F1 24 Tf 72 740 Td ({name}) Tj ET BT /F1 11 Tf 14 TL 72 700 Td " + f"({line}) Tj T* " * 12 + "ET"
    objects.append(f"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] /Contents {5 + 2 * i} 0 R /Resources << /Font << /F1 3 0 R >> >> >>")
    objects.append(f"<< /Length {len(text)} >>\nstream\n{text}\nendstream")
out, at = b"%PDF-1.6\n", []
for i, body in enumerate(objects):
    at.append(len(out))
    out += f"{i + 1} 0 obj\n{body}\nendobj\n".encode()
table = len(out)
out += f"xref\n0 {len(at) + 1}\n0000000000 65535 f \n".encode() + b"".join(b"%010d 00000 n \n" % a for a in at)
out += f"trailer\n<< /Size {len(at) + 1} /Root 1 0 R >>\nstartxref\n{table}\n%%EOF\n".encode()
open(sys.argv[1], "wb").write(out)
PY
# Where the links of the saved file go, one for each line of words: an address or >, the page and how far up it.
listed() {
  python3 -I - "$FILE" <<'PY'
import re, sys, zlib
data = open(sys.argv[1], "rb").read()
objects = {int(m[1]): m[2] for m in re.finditer(rb"(?m)^(\d+) 0 obj\b(.*?)\bendobj", data, re.S)}
for body in list(objects.values()):
    if b"/ObjStm" in body:
        raw = body[body.index(b"stream") + 6:].lstrip(b"\r").removeprefix(b"\n")
        plain, first = zlib.decompressobj().decompress(raw), int(re.search(rb"/First (\d+)", body)[1])
        head = list(map(int, plain[:first].split()))
        for number, start, end in zip(head[::2], head[1::2], head[3::2] + [len(plain) - first]):
            objects[number] = plain[first + start:first + end]
tree = next(b for b in objects.values() if re.search(rb"/Type\s*/Pages\b", b))
pages = [int(n) for n in re.findall(rb"(\d+) 0 R", re.search(rb"/Kids\s*\[([^]]*)\]", tree)[1])]
out = []
for body in objects.values():
    if not re.search(rb"/Subtype\s*/Link\b", body):
        continue
    if address := re.search(rb"/URI\s*\(([^)]*)\)", body):
        out.append(address[1].decode())
    elif place := re.search(rb"\[\s*(\d+) 0 R\s*/XYZ", body):
        out.append(f">{pages.index(int(place[1])) + 1}")
    else:
        out.append("?")
print(" ".join(sorted(out)))
PY
}

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
WAIT_S=5
win() { run "$ANDROMEDA" windows --json | jq -c "[.. | objects | select(.app_id? == \"$APP\")][0] // empty"; }
pointer() { run "$ROOT/compositor/build-debug/tests/pointer-client" 1280 720 "$@" > /dev/null; }
mapped() { run "$ANDROMEDA" windows --json | jq -e "[.. | objects | select(.app_id? == \"$APP\")] | length > 0" > /dev/null; }
logged() { grep -q "$1" "$OUT/viewer.log"; }
changed() { [[ $(grep -c "change 7[78] on 1 pages" "$OUT/viewer.log") == "$1" ]]; }
has() { [[ $(listed) == "$1" ]]; }
action() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Viewer \
    -m org.freedesktop.Application.ActivateAction "$1" "[]" '{}' > /dev/null
}
run env DBUS_SESSION_BUS_ADDRESS="$BUS" ANDROMEDA_PREVIEW_HELPER="$PREVIEW_HELPER" ANDROMEDA_LOG_LEVEL=debug \
  "$VIEWER" "$FILE" > "$OUT/viewer.log" 2>&1 &
wait_for "no Viewer window" mapped
wait_for "page 1 was not rendered" logged "shown pdf page 1"

action edit.select-all
sleep 0.5
action links.add
sleep 0.5
run wtype -s 100 "example.org/walks"
sleep 0.5
run grim "$OUT/1-panel.png"
run wtype -s 100 -k Return
wait_for "no link was made" changed 1
sleep 0.5
action file.save
LINES=$(listed | wc -w)
((LINES > 5)) || fail "the link is not on every line: $(listed)"
[[ $(listed | tr ' ' '\n' | sort -u) == "https://example.org/walks" ]] || fail "another address: $(listed)"

# With its tool a click on the link offers another place: a page by its number in Nepali digits.
action mark.link
w=$(win)
X=$(jq '.x + (.w * 0.6 | floor)' <<< "$w") Y=$(jq '.y + (.h * 0.4 | floor)' <<< "$w")
on_text() { pointer move $X $1 pause 200 press 272 pause 60 release 272; sleep 0.8; }
on_text $Y
run grim "$OUT/2-links.png"
run wtype -s 100 "३"
sleep 0.5
run wtype -k Return
wait_for "the link was not changed" changed 2
sleep 0.5
action file.save
[[ $(listed | tr ' ' '\n' | sort | uniq -c | xargs) == "$LINES >3" ]] || fail "not every line leads to page 3: $(listed)"

# Reading, a click goes there, and Alt with Left goes back.
action tool.read
sleep 0.5
on_text $Y
wait_for "the click did not go to page 3" logged "link to page 3"
sleep 0.5
run grim "$OUT/3-gone-there.png"
run wtype -M alt -k Left -m alt
sleep 1
action mark.link
sleep 0.5
on_text $Y
run wtype -s 100 "no such place" -k Return # nothing to take
sleep 0.5
changed 2 || fail "words that lead nowhere changed the link"
run wtype -k Tab -k Return # Remove Link
wait_for "the link was not taken away" changed 3
sleep 0.5
action file.save
wait_for "links are left: $(listed)" has ""
run wtype -s 200 -M ctrl -k z -m ctrl
sleep 1
action file.save
wait_for "Undo did not bring them back: $(listed)" [ "$(listed | wc -w)" == "$LINES" ]
echo "PASS words of a PDF get a link that is followed, changed and taken away"
