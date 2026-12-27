#!/usr/bin/env bash
# Viewer: a PDF gets chapters from its headings, and they are named, moved, added and taken away, by keyboard.
# Fails when:
#   - the headings do not become chapters, or a line of the text does,
#   - F2, Alt with the arrows, Add Chapter or Delete does not change the list as it should,
#   - Undo does not bring back what went,
#   - the saved file has another list than the sidebar.
# Writes viewer.log and the pictures 1-found.png, 2-changed.png and 3-new.png to $OUT (default ./artifacts/viewer-chapters).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/viewer-chapters}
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
# The chapters of the saved file in reading order, each with a > for every one it is under.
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
def ref(body, key):
    found = re.search(rb"/" + key + rb" (\d+) 0 R", body)
    return int(found[1]) if found else None
out = []
def walk(number, depth):
    while number and len(out) < 20:
        body = objects[number]
        out.append(">" * depth + re.search(rb"/Title \(([^)]*)\)", body)[1].decode().replace(" ", "_"))
        walk(ref(body, b"First"), depth + 1)
        number = ref(body, b"Next")
top = next((ref(b, b"Outlines") for b in objects.values() if b"/Catalog" in b and b"/Outlines" in b), None)
if top:
    walk(ref(objects[top], b"First"), 0)
print(" ".join(out))
PY
}

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
WAIT_S=5
mapped() { run "$ANDROMEDA" windows --json | jq -e "[.. | objects | select(.app_id? == \"$APP\")] | length > 0" > /dev/null; }
logged() { grep -q "$1" "$OUT/viewer.log"; }
changed() { [[ $(grep -c "change 59 on 0 pages" "$OUT/viewer.log") == "$1" ]]; }
has() { [[ $(listed) == "$1" ]]; }
action() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Viewer \
    -m org.freedesktop.Application.ActivateAction "$1" "[]" '{}' > /dev/null
}
run env DBUS_SESSION_BUS_ADDRESS="$BUS" ANDROMEDA_PREVIEW_HELPER="$PREVIEW_HELPER" ANDROMEDA_LOG_LEVEL=debug \
  "$VIEWER" "$FILE" > "$OUT/viewer.log" 2>&1 &
wait_for "no Viewer window" mapped
wait_for "page 1 was not rendered" logged "shown pdf page 1"

action chapters.find
wait_for "no chapters were made" changed 1
sleep 0.5
run grim "$OUT/1-found.png"
action file.save
wait_for "from the headings: $(listed)" has "Before_you_go The_river_walk The_hill_walk"

# The first one has the keys: a name, then the second goes under it.
run wtype -s 200 -k F2
sleep 0.5
run wtype -s 100 "Get ready" -s 100 -k Return
wait_for "it was not renamed" changed 2
sleep 0.5
run wtype -s 100 -k Down -s 100 -M alt -k Right -m alt
wait_for "it was not moved in" changed 3
sleep 0.5
run wtype -s 100 -M alt -k Up -m alt # it is the first one there: nothing to pass
run wtype -s 100 -k Down -s 100 -M alt -k Up -m alt
wait_for "it was not moved up" changed 4
sleep 0.5
run grim "$OUT/2-changed.png"
action file.save
wait_for "after the changes: $(listed)" has "The_hill_walk Get_ready >The_river_walk"

# A new one is named as it is made; the one that is taken away comes back.
action chapters.add
sleep 1
run grim "$OUT/3-new.png"
run wtype -s 100 "Maps" -s 100 -k Return
wait_for "none was added" changed 5
sleep 0.5
run wtype -s 100 -k Up -s 100 -k Delete
wait_for "none was taken away" changed 6
run wtype -s 200 -M ctrl -k z -m ctrl
sleep 1
action file.save
wait_for "at the end: $(listed)" has "The_hill_walk Get_ready >Maps >The_river_walk"
echo "PASS a PDF gets chapters from its headings and they change in the sidebar"
