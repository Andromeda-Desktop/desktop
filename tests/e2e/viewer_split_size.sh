#!/usr/bin/env bash
# Viewer: a PDF is split into files that are small enough to send, by keyboard.
# Fails when:
#   - a file is larger than was asked for and has more than one page,
#   - the files do not have all the pages in their order, or could have been fewer.
# Writes viewer.log and the pictures 1-each.png and 2-size.png to $OUT (default ./artifacts/viewer-split-size).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/viewer-split-size}
source "$(dirname "$0")/lib.sh"
VIEWER=${VIEWER:-$ROOT/apps/viewer/build/andromeda-viewer}
PREVIEW_HELPER=${PREVIEW_HELPER:-$ROOT/apps/viewer/build/subprojects/andromeda-preview/andromeda-preview-helper}
APP=dev.andromeda.Viewer
boot_headless 1

fail() { echo "FAIL: $*"; exit 1; }
FILE=$RUNTIME/home/Photos.pdf
mkdir -p "$RUNTIME/home"
python3 -I - "$FILE" <<'PY'
import random, sys
random.seed(1)
# Pictures of noise, which cannot be packed: two of the pages with 4 MB, one with 12 MB, two with 3 MB.
sizes = [4, 4, 12, 3, 3]
objects = [b"<< /Type /Catalog /Pages 2 0 R >>",
           f"<< /Type /Pages /Count {len(sizes)} /Kids [{' '.join(f'{3 + 3 * i} 0 R' for i in range(len(sizes)))}] >>".encode()]
for i, size in enumerate(sizes):
    objects.append(f"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 {500 + i} 700] /Contents {4 + 3 * i} 0 R /Resources << /XObject << /P {5 + 3 * i} 0 R >> >> >>".encode())
    objects.append(b"<< /Length 33 >>\nstream\nq 400 0 0 400 50 200 cm /P Do Q   \nendstream")
    objects.append(f"<< /Type /XObject /Subtype /Image /Width 1000 /Height {size * 1000} /ColorSpace /DeviceGray /BitsPerComponent 8 /Length {size * 1000000} >>\nstream\n".encode()
                   + random.randbytes(size * 1000000) + b"\nendstream")
out, at = bytearray(b"%PDF-1.6\n"), []
for i, body in enumerate(objects):
    at.append(len(out))
    out += f"{i + 1} 0 obj\n".encode() + body + b"\nendobj\n"
table = len(out)
out += f"xref\n0 {len(at) + 1}\n0000000000 65535 f \n".encode() + b"".join(b"%010d 00000 n \n" % a for a in at)
out += f"trailer\n<< /Size {len(at) + 1} /Root 1 0 R >>\nstartxref\n{table}\n%%EOF\n".encode()
open(sys.argv[1], "wb").write(out)
PY
# The pages of each file, by their widths, and its size in MB.
listed() {
  python3 -I - "${FILE%.pdf}" <<'PY'
import pathlib, re, sys, zlib
out = []
for path in pathlib.Path(sys.argv[1]).glob("*.pdf"):
    data = path.read_bytes()
    text = data
    for m in re.finditer(rb"/ObjStm.*?stream\r?\n", data, re.S):
        text += zlib.decompressobj().decompress(data[m.end():])
    pages = re.findall(rb"/MediaBox\s*\[\s*0 0 (50\d) 700", text)
    out.append("+".join(p.decode() for p in pages) + f":{len(data) / 1e6:.0f}")
print(" ".join(sorted(out)))
PY
}

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
WAIT_S=5
mapped() { run "$ANDROMEDA" windows --json | jq -e "[.. | objects | select(.app_id? == \"$APP\")] | length > 0" > /dev/null; }
logged() { grep -q "$1" "$OUT/viewer.log"; }
has() { [[ $(listed) == "$1" ]]; }
action() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Viewer \
    -m org.freedesktop.Application.ActivateAction "$1" "[]" '{}' > /dev/null
}
run env DBUS_SESSION_BUS_ADDRESS="$BUS" ANDROMEDA_PREVIEW_HELPER="$PREVIEW_HELPER" ANDROMEDA_LOG_LEVEL=debug \
  "$VIEWER" "$FILE" > "$OUT/viewer.log" 2>&1 &
wait_for "no Viewer window" mapped
wait_for "page 1 was not rendered" logged "shown pdf page 1"

action pages.split
sleep 1
run grim "$OUT/1-each.png"
# From Save round to the ways; Save has the keys again after each.
run wtype -k Tab -s 200 -k Right
sleep 0.5
run wtype -k Tab -s 200 -k Right
sleep 2
run grim "$OUT/2-size.png"
run wtype -k Return
wait_for "the files: $(listed)" has "500+501:8 502:12 503+504:6"
echo "PASS a PDF is split into files of at most 10 MB"
