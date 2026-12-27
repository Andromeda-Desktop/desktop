#!/usr/bin/env bash
# Viewer: the pages of a PDF, each of another size, go on A4, by keyboard, and back.
# Fails when:
#   - a page has another size than A4 after it, or a wide one does not have it across,
#   - a link lies elsewhere than on the words it was on,
#   - Undo does not give the pages their sizes back.
# Writes viewer.log and the pictures 1-panel.png and 2-one-size.png to $OUT (default ./artifacts/viewer-one-size).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/viewer-one-size}
source "$(dirname "$0")/lib.sh"
VIEWER=${VIEWER:-$ROOT/apps/viewer/build/andromeda-viewer}
PREVIEW_HELPER=${PREVIEW_HELPER:-$ROOT/apps/viewer/build/subprojects/andromeda-preview/andromeda-preview-helper}
APP=dev.andromeda.Viewer
boot_headless 1

fail() { echo "FAIL: $*"; exit 1; }
FILE=$RUNTIME/home/Papers.pdf
mkdir -p "$RUNTIME/home"
python3 -I - "$FILE" <<'PY'
import sys
sizes = [(595, 842), (420, 595), (960, 540), (300, 300)]
objects = ["<< /Type /Catalog /Pages 2 0 R >>",
           f"<< /Type /Pages /Count {len(sizes)} /Kids [{' '.join(f'{4 + 3 * i} 0 R' for i in range(len(sizes)))}] >>",
           "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding >>"]
for i, (w, h) in enumerate(sizes):
    text = f"BT /F1 24 Tf 30 30 Td (Page of {w} by {h}) Tj ET"
    objects.append(f"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 {w} {h}] /Contents {5 + 3 * i} 0 R /Annots [{6 + 3 * i} 0 R] /Resources << /Font << /F1 3 0 R >> >> >>")
    objects.append(f"<< /Length {len(text)} >>\nstream\n{text}\nendstream")
    objects.append(f"<< /Type /Annot /Subtype /Link /Border [0 0 0] /Rect [0 0 {w} {h}] /A << /S /URI /URI (https://example.org/) >> >>")
out, at = b"%PDF-1.6\n", []
for i, body in enumerate(objects):
    at.append(len(out))
    out += f"{i + 1} 0 obj\n{body}\nendobj\n".encode()
table = len(out)
out += f"xref\n0 {len(at) + 1}\n0000000000 65535 f \n".encode() + b"".join(b"%010d 00000 n \n" % a for a in at)
out += f"trailer\n<< /Size {len(at) + 1} /Root 1 0 R >>\nstartxref\n{table}\n%%EOF\n".encode()
open(sys.argv[1], "wb").write(out)
PY
# The size of each page of the saved file, or where each link lies.
listed() { # MediaBox|Rect
  python3 -I - "$FILE" "$1" <<'PY'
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
out = []
for n in re.findall(rb"(\d+) 0 R", re.search(rb"/Kids\s*\[([^]]*)\]", tree)[1]):
    page = objects[int(n)]
    body = page if sys.argv[2] == "MediaBox" else objects[int(re.search(rb"/Annots\s*\[\s*(\d+) 0 R", page)[1])]
    x0, y0, x1, y1 = (float(v) for v in re.search(rb"/" + sys.argv[2].encode() + rb"\s*\[([^]]*)\]", body)[1].split())
    out.append(f"{x1 - x0:.0f}x{y1 - y0:.0f}" + ("" if sys.argv[2] == "MediaBox" else f"+{x0:.0f}+{y0:.0f}"))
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
changed() { [[ $(grep -c "change 79 on 3 pages" "$OUT/viewer.log") == "$1" ]]; }
has() { [[ $(listed "$1") == "$2" ]]; }
action() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Viewer \
    -m org.freedesktop.Application.ActivateAction "$1" "[]" '{}' > /dev/null
}
run env DBUS_SESSION_BUS_ADDRESS="$BUS" ANDROMEDA_PREVIEW_HELPER="$PREVIEW_HELPER" ANDROMEDA_LOG_LEVEL=debug \
  "$VIEWER" "$FILE" > "$OUT/viewer.log" 2>&1 &
wait_for "no Viewer window" mapped
wait_for "page 1 was not rendered" logged "shown pdf page 1"

action pages.size
sleep 1
run grim "$OUT/1-panel.png"
run wtype -k Return # A4, where nothing says that Letter is used
wait_for "the pages did not change" changed 1
sleep 1
run grim "$OUT/2-one-size.png"
action file.save
wait_for "the sizes: $(listed MediaBox)" has MediaBox "595x842 595x842 842x595 595x842"
has Rect "595x842+0+0 594x842+0+0 842x474+0+61 595x595+0+124" || fail "the links: $(listed Rect)"

run wtype -s 200 -M ctrl -k z -m ctrl
sleep 1
action file.save
wait_for "after Undo: $(listed MediaBox)" has MediaBox "595x842 420x595 960x540 300x300"
echo "PASS pages of many sizes go on one, with their links, and back"
