#!/usr/bin/env bash
# Viewer: a form is sealed with a certificate made here, by keyboard, and a change to the sealed copy shows.
# Fails when:
#   - the steps from "Seal with a certificate" on do not make a certificate and write a sealed copy,
#   - the copy does not open as sealed, or openssl does not agree that the signature is one of its bytes,
#   - a copy whose page was changed afterwards does not say so,
#   - the document itself changed.
# Writes viewer.log and the pictures 1-steps.png, 2-sealed.png and 3-changed.png to $OUT (default ./artifacts/viewer-seal).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/viewer-seal}
source "$(dirname "$0")/lib.sh"
VIEWER=${VIEWER:-$ROOT/apps/viewer/build/andromeda-viewer}
PREVIEW_HELPER=${PREVIEW_HELPER:-$ROOT/apps/viewer/build/subprojects/andromeda-preview/andromeda-preview-helper}
APP=dev.andromeda.Viewer
boot_headless 1

fail() { echo "FAIL: $*"; exit 1; }
FILE=$RUNTIME/home/docs/Lease.pdf
COPIES=$RUNTIME/home/copies
mkdir -p "$(dirname "$FILE")" "$COPIES"
# A line of text and an empty box for a signature.
python3 -I - "$FILE" <<'PY'
import sys
page = b"BT /F1 20 Tf 40 500 Td (The rent is 25,000 a month) Tj ET"
objects = [b"<< /Type /Catalog /Pages 2 0 R /AcroForm << /Fields [6 0 R] >> >>", b"<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
           b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 420 595] /Contents 4 0 R /Annots [6 0 R] /Resources << /Font << /F1 5 0 R >> >> >>",
           f"<< /Length {len(page)} >>\nstream\n".encode() + page + b"\nendstream",
           b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>",
           b"<< /Type /Annot /Subtype /Widget /FT /Sig /T (Signature) /F 4 /Rect [40 380 240 440] /P 3 0 R >>"]
out, at = b"%PDF-1.6\n", []
for i, body in enumerate(objects):
    at.append(len(out))
    out += f"{i + 1} 0 obj\n".encode() + body + b"\nendobj\n"
table = len(out)
out += f"xref\n0 {len(at) + 1}\n0000000000 65535 f \n".encode() + b"".join(b"%010d 00000 n \n" % a for a in at)
out += f"trailer\n<< /Size {len(at) + 1} /Root 1 0 R >>\nstartxref\n{table}\n%%EOF\n".encode()
open(sys.argv[1], "wb").write(out)
PY
before=$(sha256sum "$FILE")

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
DBUS_SESSION_BUS_ADDRESS=$BUS python3 "$ROOT/tests/e2e/mock_save_portal.py" "$COPIES" > "$OUT/portal.log" 2>&1 &
offered() { grep -q ready "$OUT/portal.log"; }
wait_for "no file dialog" offered
run env DBUS_SESSION_BUS_ADDRESS="$BUS" ANDROMEDA_PREVIEW_HELPER="$PREVIEW_HELPER" ANDROMEDA_LOG_LEVEL=debug \
  "$VIEWER" "$FILE" > "$OUT/viewer.log" 2>&1 &
wait_for "no Viewer window" mapped
wait_for "page 1 was not rendered" logged "shown pdf page 1"
key() { run wtype -s 150 "$@"; sleep 0.5; }

action sign.seal
sleep 0.8
key -k Return # Make your own
key -M ctrl -k a -m ctrl
key "Asha Rai"
run grim "$OUT/1-steps.png"
key -k Return
wait_for "no certificate was made" logged "a certificate was made here"
sleep 0.5
key -k Return # Seal a copy
wait_for "no copy was sealed" logged "sealed a copy"
wait_for "the copy does not open as sealed" logged "1 seals, standing 1"
sleep 0.7
run grim "$OUT/2-sealed.png"
COPY="$COPIES/Lease sealed.pdf"
[[ -s $COPY ]] || fail "there is no sealed copy"
[[ $(sha256sum "$FILE") == "$before" ]] || fail "the document itself changed"

# The same again without a line of ours: the bytes the seal covers and the signature over them.
python3 -I - "$COPY" "$OUT" <<'PY'
import re, sys
data = open(sys.argv[1], "rb").read()
_, a, b, c = map(int, re.search(rb"/ByteRange ?\[ ?(\d+) (\d+) (\d+) (\d+)", data).groups())
assert b + c == len(data), "the seal does not cover the whole file"
open(sys.argv[2] + "/covered", "wb").write(data[:a] + data[b:])
der = bytes.fromhex(data[a + 1:b - 1].decode())
open(sys.argv[2] + "/signature.der", "wb").write(der[: 4 + int.from_bytes(der[2:4], "big")])
PY
openssl cms -verify -noverify -binary -inform DER -in "$OUT/signature.der" -content "$OUT/covered" -out /dev/null 2> "$OUT/openssl.log" \
  || fail "openssl does not take the signature: $(cat "$OUT/openssl.log")"

# Someone gives page 1 another text after the seal.
python3 -I - "$COPY" "$COPIES/Changed.pdf" <<'PY'
import re, sys
data = open(sys.argv[1], "rb").read()
number = int(re.search(rb"/Contents (\d+) 0 R", data).group(1))
page = b"BT /F1 20 Tf 40 500 Td (The rent is 95,000 a month) Tj ET"
last = int(re.findall(rb"startxref\s+(\d+)", data)[-1])
root = re.findall(rb"/Root (\d+ 0 R)", data)[-1].decode()
size = int(re.findall(rb"/Size (\d+)", data)[-1])
at = len(data)
data += f"{number} 0 obj\n<< /Length {len(page)} >>\nstream\n".encode() + page + b"\nendstream\nendobj\n"
table = len(data)
data += f"xref\n{number} 1\n{at:010} 00000 n \ntrailer\n<< /Size {size} /Root {root} /Prev {last} >>\nstartxref\n{table}\n%%EOF\n".encode()
open(sys.argv[2], "wb").write(data)
PY
FILE=$COPIES/Changed.pdf
run env DBUS_SESSION_BUS_ADDRESS="$BUS" "$VIEWER" "$FILE" > "$OUT/second.log" 2>&1 &
wait_for "the changed copy does not say that it changed" logged "1 seals, standing 4"
sleep 0.7
run grim "$OUT/3-changed.png"
echo "PASS a form is sealed by keyboard, openssl agrees, and a later change shows"
