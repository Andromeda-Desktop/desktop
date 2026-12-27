#!/usr/bin/env bash
# Viewer: a folder of photos of printed sheets becomes one PDF whose pages are clean and whose words can be searched.
# Fails when:
#   - the folder does not become a PDF beside it, or its pictures come in another order than people count (2 before 10),
#   - the sheets are not cut out of what they lie on, or the words that were read are not in the saved file,
#   - undo does not bring the pictures back as they came, or changes the file.
# Writes viewer.log and the picture 1-scans.png to $OUT (default ./artifacts/viewer-scans).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/viewer-scans}
source "$(dirname "$0")/lib.sh"
VIEWER=${VIEWER:-$ROOT/apps/viewer/build/andromeda-viewer}
PREVIEW_HELPER=${PREVIEW_HELPER:-$ROOT/apps/viewer/build/subprojects/andromeda-preview/andromeda-preview-helper}
APP=dev.andromeda.Viewer
boot_headless 1

fail() { echo "FAIL: $*"; exit 1; }
FOLDER="$RUNTIME/home/docs/Tenancy papers"
FILE="$FOLDER.pdf"
mkdir -p "$FOLDER"
# Light sheets with dark lines on a dark table, a little crooked: the first stands upright, the second lies wide.
python3 -I - "$FOLDER/Scan 2.png" 480 640 "$FOLDER/Scan 10.png" 640 400 <<'PY'
import math, struct, sys, zlib
args = sys.argv[1:]
for path, w, h in zip(args[::3], map(int, args[1::3]), map(int, args[2::3])):
    width, height = w + 160, h + 160
    sin, cos = math.sin(math.radians(2)), math.cos(math.radians(2))
    rows = bytearray()
    for y in range(height):
        rows.append(0)
        for x in range(width):
            dx, dy = x - width / 2, y - height / 2
            u, v = dx * cos + dy * sin + w / 2, dy * cos - dx * sin + h / 2
            if not (0 <= u < w and 0 <= v < h):
                value = 40 + (x * 7 + y * 13) % 11
            elif 40 < u < w - 40 - (int(v) // 24 * 37) % 90 and 60 < v < h - 60 and v % 24 < 9 and u % 11 < 8:
                value = 40
            else:
                value = 215 - int(30 * u / w)
            rows += bytes((value, value, value))
    chunk = lambda kind, data: struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    head = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    open(path, "wb").write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", head) + chunk(b"IDAT", zlib.compress(bytes(rows))) + chunk(b"IEND", b""))
PY
# For each page of the file "upright" or "wide", and the words on it, by the letters in the text nobody sees.
told() {
  python3 -I - "$1" <<'PY'
import re, sys, zlib
data = open(sys.argv[1], "rb").read()
objects = {int(m[1]): m[2] for m in re.finditer(rb"(?:^|\n)(\d+) 0 obj\s*(.*?)\s*endobj", data, re.S)}
root = int(re.findall(rb"/Root (\d+) 0 R", data)[-1])
top = objects[int(re.search(rb"/Pages (\d+) 0 R", objects[root])[1])]
for kid in re.findall(rb"(\d+) 0 R", re.search(rb"/Kids\s*\[(.*?)\]", top, re.S)[1]):
    page = objects[int(kid)]
    w, h = map(float, re.search(rb"/MediaBox\s*\[\s*0 0 ([\d.]+) ([\d.]+)", page).groups())
    body = objects[int(re.search(rb"/Contents (\d+) 0 R", page)[1])]
    body = body[body.index(b"stream") + 6:body.rindex(b"endstream")].lstrip(b"\r\n")
    try:
        body = zlib.decompressobj().decompress(body)
    except zlib.error:
        pass
    words = ["".join(chr(int(x[i:i + 4], 16)) for i in range(0, len(x), 4)) for x in re.findall(rb"<([0-9a-f]+)> Tj", body)]
    print("upright" if w < h else "wide", *words, end="; ")
PY
}

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
DBUS_SESSION_BUS_ADDRESS=$BUS python3 "$ROOT/tests/e2e/mock_picture_text.py" > "$OUT/text.log" 2>&1 &
WAIT_S=10
wait_for "the text service did not start" grep -q ready "$OUT/text.log"
mapped() { run "$ANDROMEDA" windows --json | jq -e "[.. | objects | select(.app_id? == \"$APP\")] | length > 0" > /dev/null; }
logged() { grep -q "$1" "$OUT/viewer.log"; }
action() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Viewer \
    -m org.freedesktop.Application.ActivateAction "$1" "[]" '{}' > /dev/null
}
run env DBUS_SESSION_BUS_ADDRESS="$BUS" ANDROMEDA_PREVIEW_HELPER="$PREVIEW_HELPER" ANDROMEDA_LOG_LEVEL=debug \
  "$VIEWER" "$FOLDER" > "$OUT/viewer.log" 2>&1 &
wait_for "no Viewer window" mapped
wait_for "the pictures were not put into a file" logged "scans: 2 of 2 pictures in a new file"
wait_for "the pages were not cleaned and read" logged "scans: 2 of 2 pages, 2 changed, 2 with words"
wait_for "the file was not saved" logged "saved "
[[ $(told "$FILE") == "upright Rent भाडा; wide Rent भाडा; " ]] || fail "the saved file holds: $(told "$FILE")"
sleep 0.7
run grim "$OUT/1-scans.png"

before=$(sha256sum < "$FILE")
action edit.undo
wait_for "undo did not take the cleaning back" logged "change 28 on 2 pages"
[[ $(sha256sum < "$FILE") == "$before" ]] || fail "undo changed the file"
echo "PASS a folder of scans becomes a clean PDF whose words can be searched"
