#!/usr/bin/env bash
# Viewer: the pictures inside a PDF come out as files, by keyboard.
# Fails when:
#   - a photo in it does not come out as the same JPEG, or one that is on two pages comes out twice,
#   - a picture that fades loses how, or its colours,
#   - they are not in a folder of their own, named by their pages, or Email attaches something else than them.
# Writes viewer.log, portal.log and the pictures 1-found.png and 2-saved.png to $OUT (default ./artifacts/viewer-take-pictures).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/viewer-take-pictures}
source "$(dirname "$0")/lib.sh"
VIEWER=${VIEWER:-$ROOT/apps/viewer/build/andromeda-viewer}
PREVIEW_HELPER=${PREVIEW_HELPER:-$ROOT/apps/viewer/build/subprojects/andromeda-preview/andromeda-preview-helper}
APP=dev.andromeda.Viewer
boot_headless 1

fail() { echo "FAIL: $*"; exit 1; }
FILE=$RUNTIME/home/docs/Leaflet.pdf
COPIES=$RUNTIME/home/copies
mkdir -p "$(dirname "$FILE")" "$COPIES"
python3 -I - "$FILE" "$OUT/photo.jpg" <<'PY'
import base64, sys, zlib
photo = base64.b64decode("/9j/4AAQSkZJRgABAQAAAQABAAD/2wBDABsSFBcUERsXFhceHBsgKEIrKCUlKFE6PTBCYFVlZF9VXVtqeJmBanGQc1tdhbWGkJ6jq62rZ4C8ybqmx5moq6T/wAALCAAgADABAREA/8QAFQABAQAAAAAAAAAAAAAAAAAABAb/xAAVEAEBAAAAAAAAAAAAAAAAAAAAA//aAAgBAQAAPwCekZIyRkjJGSQcjJGSMkZIySDkZIyRkjJGSQcjJGSMkZIyT//Z")
open(sys.argv[2], "wb").write(photo)
def stream(head, data):
    return f"<< {head} /Length {len(data)} >>\nstream\n".encode() + data + b"\nendstream"
def page(contents, names):
    return f"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] /Contents {contents} 0 R /Resources << /XObject << {names} >> >> >>".encode()
image = "/Type /XObject /Subtype /Image /BitsPerComponent 8"
# Two pages with the same photo; the second has a picture of 40 x 30 that shows only on its right half.
objects = [b"<< /Type /Catalog /Pages 2 0 R >>", b"<< /Type /Pages /Count 2 /Kids [3 0 R 4 0 R] >>",
           page(5, "/A 7 0 R"), page(6, "/A 7 0 R /B 8 0 R"),
           stream("", b"q 480 0 0 320 50 450 cm /A Do Q"), stream("", b"q 240 0 0 160 50 600 cm /A Do Q q 200 0 0 150 50 300 cm /B Do Q"),
           stream(f"{image} /Width 48 /Height 32 /ColorSpace /DeviceGray /Filter /DCTDecode", photo),
           stream(f"{image} /Width 40 /Height 30 /ColorSpace /DeviceRGB /SMask 9 0 R", bytes(v for y in range(30) for x in range(40) for v in (x * 6, y * 8, 90))),
           stream(f"{image} /Width 40 /Height 30 /ColorSpace /DeviceGray", bytes(255 if x > 19 else 0 for y in range(30) for x in range(40)))]
out, at = bytearray(b"%PDF-1.6\n"), []
for i, body in enumerate(objects):
    at.append(len(out))
    out += f"{i + 1} 0 obj\n".encode() + body + b"\nendobj\n"
table = len(out)
out += f"xref\n0 {len(at) + 1}\n0000000000 65535 f \n".encode() + b"".join(b"%010d 00000 n \n" % a for a in at)
out += f"trailer\n<< /Size {len(at) + 1} /Root 1 0 R >>\nstartxref\n{table}\n%%EOF\n".encode()
open(sys.argv[1], "wb").write(out)
PY
came_out() {
  python3 -I - "$COPIES/Leaflet" "$OUT/photo.jpg" <<'PY'
import pathlib, struct, sys, zlib
folder = pathlib.Path(sys.argv[1])
names = sorted(p.name for p in folder.iterdir())
assert names == ["Page 1, picture 1.jpg", "Page 2, picture 1.png"], names
assert (folder / names[0]).read_bytes() == open(sys.argv[2], "rb").read(), "not the same photo"
png = (folder / names[1]).read_bytes()
at, data = 8, b""
while at < len(png):
    size, kind = struct.unpack(">I4s", png[at:at + 8])
    if kind == b"IHDR":
        wide, high, bits, colours = struct.unpack(">IIBB", png[at + 8:at + 18])
    if kind == b"IDAT":
        data += png[at + 8:at + 8 + size]
    at += size + 12
assert (wide, high, bits, colours) == (40, 30, 8, 6), (wide, high, bits, colours)
rows, before = zlib.decompress(data), bytes(160)
for y in range(30):
    how, row = rows[y * 161], bytearray(rows[y * 161 + 1:(y + 1) * 161])
    for i in range(160):
        left, up, slant = row[i - 4] if i > 3 else 0, before[i], before[i - 4] if i > 3 else 0
        near = min((left, up, slant), key=lambda v: abs(left + up - slant - v))
        row[i] = (row[i] + (0, left, up, (left + up) // 2, near)[how]) % 256
    before = bytes(row)
    assert row[4 * 5 + 3] == 0 and tuple(row[4 * 30:4 * 31]) == (180, y * 8, 90, 255), (y, tuple(row[4 * 30:4 * 31]))
PY
}

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
DBUS_SESSION_BUS_ADDRESS=$BUS python3 "$ROOT/tests/e2e/mock_save_portal.py" "$COPIES" > "$OUT/portal.log" 2>&1 &
WAIT_S=5
wait_for "the mock portal did not start" grep -q ready "$OUT/portal.log"
mapped() { run "$ANDROMEDA" windows --json | jq -e "[.. | objects | select(.app_id? == \"$APP\")] | length > 0" > /dev/null; }
logged() { grep -q "$1" "$OUT/viewer.log"; }
action() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Viewer \
    -m org.freedesktop.Application.ActivateAction "$1" "[]" '{}' > /dev/null
}
mkdir -p "$RUNTIME/bin"
printf '#!/bin/sh\nprintf "%%s\\n" "$@" > "%s"\n' "$OUT/mail.txt" > "$RUNTIME/bin/xdg-email"
chmod +x "$RUNTIME/bin/xdg-email"
rm -f "$OUT/mail.txt"
run env PATH="$RUNTIME/bin:$PATH" DBUS_SESSION_BUS_ADDRESS="$BUS" ANDROMEDA_PREVIEW_HELPER="$PREVIEW_HELPER" ANDROMEDA_LOG_LEVEL=debug \
  "$VIEWER" "$FILE" > "$OUT/viewer.log" 2>&1 &
wait_for "no Viewer window" mapped
wait_for "page 1 was not rendered" logged "shown pdf page 1"

action file.take-pictures
wait_for "it did not look for pictures" logged "2 pictures inside"
sleep 0.5
run grim "$OUT/1-found.png"
run wtype -k Return
wait_for "nothing was saved" logged "copy saved"
came_out || fail "the pictures are not what is in the document"
sleep 0.3
run grim "$OUT/2-saved.png"
echo "PASS the pictures inside a PDF are saved as they are in it"

action file.take-pictures
wait_for "it did not look again" eval '[[ $(grep -c "2 pictures inside" "$OUT/viewer.log") == 2 ]]'
sleep 0.5
run wtype -k Tab -s 200 -k Return
wait_for "no mail" test -s "$OUT/mail.txt"
[[ $(sed 's#.*/##' "$OUT/mail.txt" | tr '\n' ';') == "--attach;Page 1, picture 1.jpg;--attach;Page 2, picture 1.png;" ]] || fail "the mail has $(cat "$OUT/mail.txt")"
echo "PASS they go into a mail"
