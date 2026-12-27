#!/usr/bin/env bash
# Viewer: a name is hidden for good in a copy, by keyboard.
# Fails when:
#   - typing a name under Hide and Enter do not mark every place of it, its spelling in the other script too,
#   - Hide for good does not write a copy beside the document, or the copy still says the name anywhere,
#   - the document itself changed.
# Writes viewer.log and the pictures 1-marked.png and 2-hidden.png to $OUT (default ./artifacts/viewer-hide).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/viewer-hide}
source "$(dirname "$0")/lib.sh"
VIEWER=${VIEWER:-$ROOT/apps/viewer/build/andromeda-viewer}
PREVIEW_HELPER=${PREVIEW_HELPER:-$ROOT/apps/viewer/build/subprojects/andromeda-preview/andromeda-preview-helper}
APP=dev.andromeda.Viewer
boot_headless 1

fail() { echo "FAIL: $*"; exit 1; }
FILE=$RUNTIME/home/docs/Lease.pdf
mkdir -p "$(dirname "$FILE")"
# The name twice in Latin letters, once in Devanagari through a table of what the codes say, and as the title.
python3 -I - "$FILE" <<'PY'
import sys
page = b"BT /F1 20 Tf 40 500 Td (The tenant Asha Rai pays the rent) Tj 0 -40 Td (Signed by Asha Rai) Tj /F2 20 Tf 0 -40 Td (abcdefgh) Tj ET"
codes = dict(zip("abcdefgh", "\u0906\u0936\u093e \u0930\u093e\u0908\u0964"))
says = "/CIDInit /ProcSet findresource begin 12 dict begin begincmap 1 begincodespacerange <00> <ff> endcodespacerange 8 beginbfchar " + " ".join(
    f"<{ord(k):02x}> <{ord(v):04x}>" for k, v in codes.items()) + " endbfchar endcmap end end"
stream = lambda data: f"<< /Length {len(data)} >>\nstream\n".encode() + data + b"\nendstream"
objects = [b"<< /Type /Catalog /Pages 2 0 R >>", b"<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
           b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 420 595] /Contents 4 0 R /Resources << /Font << /F1 5 0 R /F2 6 0 R >> >> >>", stream(page),
           b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>", b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /ToUnicode 7 0 R >>",
           stream(says.encode()), b"<< /Title (Lease of Asha Rai) >>"]
out, at = b"%PDF-1.6\n", []
for i, body in enumerate(objects):
    at.append(len(out))
    out += f"{i + 1} 0 obj\n".encode() + body + b"\nendobj\n"
table = len(out)
out += f"xref\n0 {len(at) + 1}\n0000000000 65535 f \n".encode() + b"".join(b"%010d 00000 n \n" % a for a in at)
out += f"trailer\n<< /Size {len(at) + 1} /Root 1 0 R /Info 8 0 R >>\nstartxref\n{table}\n%%EOF\n".encode()
open(sys.argv[1], "wb").write(out)
PY
before=$(sha256sum "$FILE")
# What a file says once its streams are opened, the letters of a line together.
says() {
  python3 -I - "$1" <<'PY'
import re, sys, zlib
data = open(sys.argv[1], "rb").read()
parts = [data]
for m in re.finditer(rb"stream\r?\n", data):
    try:
        parts.append(zlib.decompressobj().decompress(data[m.end():]))
    except zlib.error:
        pass
for part in parts:
    text = part.decode("latin-1")
    print(text)
    for line in re.findall(r"\[(.*?)\]\s*TJ", text, re.S):
        print("".join(re.findall(r"\((.*?)\)", line, re.S)))
PY
}

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
WAIT_S=5
mapped() { run "$ANDROMEDA" windows --json | jq -e "[.. | objects | select(.app_id? == \"$APP\")] | length > 0" > /dev/null; }
logged() { grep -q "$1" "$OUT/viewer.log"; }
action() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Viewer \
    -m org.freedesktop.Application.ActivateAction "$1" "[]" '{}' > /dev/null
}
run env DBUS_SESSION_BUS_ADDRESS="$BUS" ANDROMEDA_PREVIEW_HELPER="$PREVIEW_HELPER" ANDROMEDA_LOG_LEVEL=debug \
  "$VIEWER" "$FILE" > "$OUT/viewer.log" 2>&1 &
wait_for "no Viewer window" mapped
wait_for "page 1 was not rendered" logged "shown pdf page 1"

action tool.hide
sleep 0.7
action search.open 2> /dev/null || true
run wtype -M ctrl f -m ctrl
sleep 0.3
run wtype "Asha Rai"
sleep 0.5
run wtype -k Return
sleep 0.7
run grim "$OUT/1-marked.png"
action hide.go
wait_for "not all three places were marked" logged "hiding 3 places"
COPY="$(dirname "$FILE")/Lease, hidden.pdf"
copied() { [[ -s $COPY ]]; }
wait_for "there is no copy" copied
wait_for "the copy was not read back" logged "hid 3 boxes"
sleep 0.7
run grim "$OUT/2-hidden.png"
says "$COPY" > "$OUT/copy.txt"
grep -q "tenant" "$OUT/copy.txt" || fail "the copy lost the words around the name"
! grep -q "Asha\|abcdefg" "$OUT/copy.txt" || fail "the copy still says the name"
[[ $(sha256sum "$FILE") == "$before" ]] || fail "the document itself changed"
echo "PASS a name is hidden for good in both scripts, in a copy"
