#!/usr/bin/env bash
# Viewer: page numbers, the file's name and words go on every page, and off again, by keyboard.
# Fails when:
#   - the panel does not open, or the number does not move with the arrows,
#   - the name, the words or a number is missing on a page, or a number is not as the first one was typed,
#   - the panel does not know what the pages have when it opens again,
#   - "Take off" leaves anything on a page.
# Writes viewer.log and the pictures 1-panel.png, 2-pages.png and 3-again.png to $OUT (default ./artifacts/viewer-header).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/viewer-header}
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
pages = 3
objects = ["<< /Type /Catalog /Pages 2 0 R >>",
           f"<< /Type /Pages /Count {pages} /Kids [{' '.join(f'{4 + 2 * i} 0 R' for i in range(pages))}] >>",
           "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding >>"]
for i in range(pages):
    text = f"BT /F1 14 Tf 72 700 Td (Walk) Tj ET"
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
# What the pages show, one after the other: the words at their edges are forms in a form of the page.
shown() {
  python3 -I - "$FILE" <<'PY'
import re, sys, zlib
data = open(sys.argv[1], "rb").read()
objects = {}
def keep(number, body):
    objects[number] = body
for m in re.finditer(rb"(?m)^(\d+) 0 obj\b(.*?)\bendobj", data, re.S):
    keep(int(m[1]), m[2])
def stream(body):
    raw = body[body.index(b"stream") + 6:].lstrip(b"\r").removeprefix(b"\n")
    return zlib.decompressobj().decompress(raw) if b"/FlateDecode" in body else raw[:raw.rindex(b"endstream")]
for body in list(objects.values()):
    if b"/ObjStm" in body:
        plain, first = stream(body), int(re.search(rb"/First (\d+)", body)[1])
        head = list(map(int, plain[:first].split()))
        for number, at, end in zip(head[::2], head[1::2], head[3::2] + [len(plain) - first]):
            keep(number, plain[first + at:first + end])
def words(body, depth=0):
    if b"stream" not in body or depth > 3:
        return b""
    names = dict(re.findall(rb"/([A-Za-z]\w*) (\d+) 0 R", body[:body.index(b"stream")]))
    out = b""
    for text, name in re.findall(rb"\(([^)]*)\) Tj|/(\w+) Do", stream(body)):
        out += text or words(objects.get(int(names.get(name, 0)), b""), depth + 1)
    return out
# The forms of the pages' edges are those that draw several others.
edges = {words(b) for b in objects.values() if b"/Form" in b and b"stream" in b and stream(b).count(b" Do") > 1}
print(" ".join(sorted(e.decode("latin-1").replace(" ", "_") for e in edges)))
PY
}

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
WAIT_S=5
mapped() { run "$ANDROMEDA" windows --json | jq -e "[.. | objects | select(.app_id? == \"$APP\")] | length > 0" > /dev/null; }
logged() { grep -q "$1" "$OUT/viewer.log"; }
changed() { [[ $(grep -c "change 44 on 3 pages" "$OUT/viewer.log") == "$1" ]]; }
has() { [[ $(shown) == "$1" ]]; }
action() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Viewer \
    -m org.freedesktop.Application.ActivateAction "$1" "[]" '{}' > /dev/null
}
run env DBUS_SESSION_BUS_ADDRESS="$BUS" ANDROMEDA_PREVIEW_HELPER="$PREVIEW_HELPER" ANDROMEDA_LOG_LEVEL=debug \
  "$VIEWER" "$FILE" > "$OUT/viewer.log" 2>&1 &
wait_for "no Viewer window" mapped
wait_for "page 1 was not rendered" logged "shown pdf page 1"

# The button at the end has the focus; the next step from there is the page.
action pages.numbers
sleep 1.5
run wtype -s 100 -k Tab
run wtype -s 200 -k Right # the number goes to the right
run wtype -s 100 -k Tab -s 100 -k Tab -k Return # the file's name
sleep 0.4
run wtype -s 100 -k Tab -s 100 -k Tab -k Return # words, which are typed at once
sleep 0.4
run wtype -s 100 "For members"
sleep 0.4
run grim "$OUT/1-panel.png"
run wtype -s 100 -k Return
wait_for "nothing went on the pages" changed 1
action file.save
wait_for "on the pages is: $(shown)" has "WalksFor_members1 WalksFor_members2 WalksFor_members3"
grep -qa "/Place 5" "$FILE" || fail "the number did not move to the right"
run grim "$OUT/2-pages.png"

# Again: all of it is known, and goes with the button before the last one.
action pages.numbers
sleep 1.5
run grim "$OUT/3-again.png"
run wtype -s 100 -M shift -k Tab -m shift
run wtype -s 200 -k Return
wait_for "it was not taken off" changed 2
action file.save
wait_for "left on the pages is: $(shown)" has ""
echo "PASS a header and page numbers go on every page and off again"
