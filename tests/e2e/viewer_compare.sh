#!/usr/bin/env bash
# Viewer: a document is compared with an older version of it that is chosen in the file dialog.
# Fails when:
#   - the two do not stand side by side with the one changed word found, and the one drawn box,
#   - a change to one of them does not compare them again,
#   - ending the comparison takes the window with it, or changes a file.
# Writes viewer.log and the pictures 1-changes.png, 2-turned.png and 3-done.png to $OUT (default ./artifacts/viewer-compare).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/viewer-compare}
source "$(dirname "$0")/lib.sh"
VIEWER=${VIEWER:-$ROOT/apps/viewer/build/andromeda-viewer}
PREVIEW_HELPER=${PREVIEW_HELPER:-$ROOT/apps/viewer/build/subprojects/andromeda-preview/andromeda-preview-helper}
APP=dev.andromeda.Viewer
boot_headless 1

fail() { echo "FAIL: $*"; exit 1; }
DOCS=$RUNTIME/home/docs
mkdir -p "$DOCS"
# Two pages; the newer version has another amount, lower on the page, and a box around nothing on page 2.
python3 -I - "$DOCS" <<'PY'
import sys
def write(path, pages):
    objects = [b"<< /Type /Catalog /Pages 2 0 R >>", b"<< /Type /Pages /Count 2 /Kids [4 0 R 6 0 R] >>",
               b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>"]
    for i, page in enumerate(pages):
        objects.append(f"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 420 595] /Contents {5 + 2 * i} 0 R /Resources << /Font << /F1 3 0 R >> >> >>".encode())
        objects.append(f"<< /Length {len(page)} >>\nstream\n".encode() + page + b"\nendstream")
    out, at = b"%PDF-1.6\n", []
    for i, body in enumerate(objects):
        at.append(len(out))
        out += f"{i + 1} 0 obj\n".encode() + body + b"\nendobj\n"
    table = len(out)
    out += f"xref\n0 {len(at) + 1}\n0000000000 65535 f \n".encode() + b"".join(b"%010d 00000 n \n" % a for a in at)
    out += f"trailer\n<< /Size {len(at) + 1} /Root 1 0 R >>\nstartxref\n{table}\n%%EOF\n".encode()
    open(path, "wb").write(out)
def lines(top, amount):
    said = ["This is about a flat on Lake Road", f"The rent is {amount} a month", "It is paid on the first day"]
    return b"".join(b"BT /F1 18 Tf 40 %d Td (%s) Tj ET\n" % (top - 30 * i, s.encode()) for i, s in enumerate(said))
second = b"BT /F1 18 Tf 40 500 Td (Both sides keep a copy) Tj ET\n"
write(sys.argv[1] + "/Lease 1.pdf", [lines(500, "25,000"), second])
write(sys.argv[1] + "/Lease 2.pdf", [lines(440, "35,000"), second + b"2 w 60 200 200 90 re S\n"])
PY
touch -d "1 hour ago" "$DOCS/Lease 1.pdf"
before=$(sha256sum "$DOCS"/*)

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
WAIT_S=5
mapped() { run "$ANDROMEDA" windows --json | jq -e "[.. | objects | select(.app_id? == \"$APP\")] | length > 0" > /dev/null; }
logged() { grep -q "$1" "$OUT/viewer.log"; }
twice() { (( $(grep -c "$1" "$OUT/viewer.log") >= 2 )); }
action() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Viewer \
    -m org.freedesktop.Application.ActivateAction "$1" "[]" '{}' > /dev/null
}
DBUS_SESSION_BUS_ADDRESS=$BUS python3 "$ROOT/tests/e2e/mock_save_portal.py" "$DOCS" "$DOCS/Lease 1.pdf" > "$OUT/portal.log" 2>&1 &
offered() { grep -q ready "$OUT/portal.log"; }
wait_for "no file dialog" offered
run env DBUS_SESSION_BUS_ADDRESS="$BUS" ANDROMEDA_PREVIEW_HELPER="$PREVIEW_HELPER" ANDROMEDA_LOG_LEVEL=debug \
  "$VIEWER" "$DOCS/Lease 2.pdf" > "$OUT/viewer.log" 2>&1 &
wait_for "no Viewer window" mapped
wait_for "page 1 was not rendered" logged "shown pdf page 1"

action compare.with
wait_for "the changed amount was not found alone" logged "1 changes in the words, 2 pairs of pages"
wait_for "the box was not found" logged "2 changes with those that are no words"
action compare.next
sleep 0.7
run grim "$OUT/1-changes.png"

action tool.pages
sleep 0.5
run wtype -M ctrl -k a -m ctrl
sleep 0.3
action view.turn-right
sleep 0.5
action tool.read
wait_for "a changed document was not compared again" twice "changes in the words"
sleep 0.7
run grim "$OUT/2-turned.png"
action edit.undo

action compare.end
sleep 0.5
run grim "$OUT/3-done.png"
mapped || fail "the window went with the comparison"
logged "comparison ended" || fail "the comparison did not end"
[[ $(sha256sum "$DOCS"/*) == "$before" ]] || fail "a file changed"
echo "PASS an older version is chosen, its two changes are found, and the comparison ends"
