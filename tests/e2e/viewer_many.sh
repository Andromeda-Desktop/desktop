#!/usr/bin/env bash
# Viewer: a folder of PDFs opens, and one panel makes copies of all of them, by keyboard.
# Fails when:
#   - the page numbers do not go on from file to file, or skip the pages of a file that was left out,
#   - a copy has no watermark, or its picture does not get smaller,
#   - a file that needs a password stops the others, or is left out without a word,
#   - copies with a password open without one, or land among the ones made before,
#   - a file itself changes.
# Writes viewer.log and the pictures 1-choices.png, 2-left.png and 3-password.png to $OUT (default ./artifacts/viewer-many).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/viewer-many}
source "$(dirname "$0")/lib.sh"
VIEWER=${VIEWER:-$ROOT/apps/viewer/build/andromeda-viewer}
PREVIEW_HELPER=${PREVIEW_HELPER:-$ROOT/apps/viewer/build/subprojects/andromeda-preview/andromeda-preview-helper}
APP=dev.andromeda.Viewer
boot_headless 1

fail() { echo "FAIL: $*"; exit 1; }
DOCS=$RUNTIME/home/Reports
mkdir -p "$DOCS"
# April has two pages and a picture, June two, May one; Locked needs a password.
python3 -I - "$DOCS" <<'PY'
import sys
def pdf(name, pages, picture=False, locked=False):
    kids = " ".join(f"{i + 3} 0 R" for i in range(pages))
    use = "<< /XObject << /Im 20 0 R >> >>" if picture else "<< >>"
    objects = {1: b"<< /Type /Catalog /Pages 2 0 R >>", 2: f"<< /Type /Pages /Count {pages} /Kids [{kids}] >>".encode()}
    for i in range(pages):
        objects[i + 3] = f"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 400 600] /Resources {use} /Contents 21 0 R >>".encode()
    draw = b"q 300 0 0 300 50 200 cm /Im Do Q" if picture else b"0 0 1 RG 50 50 300 500 re S"
    objects[21] = b"<< /Length %d >>\nstream\n%s\nendstream" % (len(draw), draw)
    if picture:
        dots = bytes((x * y // 40 + 60 * c) % 256 for y in range(900) for x in range(900) for c in range(3))
        head = b"<< /Subtype /Image /Width 900 /Height 900 /BitsPerComponent 8 /ColorSpace /DeviceRGB /Length %d >>" % len(dots)
        objects[20] = head + b"\nstream\n" + dots + b"\nendstream"
    if locked:
        objects[22] = b"<< /Filter /Standard /V 1 /R 2 /P -4 /O <%s> /U <%s> >>" % (b"1f" * 32, b"2e" * 32)
    out, at = b"%PDF-1.6\n", {}
    for number, body in sorted(objects.items()):
        at[number] = len(out)
        out += b"%d 0 obj\n%s\nendobj\n" % (number, body)
    table = len(out)
    out += b"xref\n0 1\n0000000000 65535 f \n" + b"".join(b"%d 1\n%010d 00000 n \n" % (n, a) for n, a in at.items())
    more = b" /Encrypt 22 0 R /ID [<00> <00>]" if locked else b""
    out += b"trailer\n<< /Size 23 /Root 1 0 R%s >>\nstartxref\n%d\n%%%%EOF\n" % (more, table)
    open(f"{sys.argv[1]}/{name}.pdf", "wb").write(out)
pdf("April", 2, picture=True)
pdf("June", 2)
pdf("Locked", 1, locked=True)
pdf("May", 1)
PY
# What was written on the pages of a file, each once.
written() {
  python3 -I - "$1" <<'PY'
import re, sys, zlib
data, found = open(sys.argv[1], "rb").read(), []
for m in re.finditer(rb"stream\r?\n", data):
    try:
        found += re.findall(rb"\(([^)]*)\) Tj", zlib.decompressobj().decompress(data[m.end():]))
    except zlib.error:
        pass
print(" ".join(sorted({w.decode("latin-1") for w in found})))
PY
}

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
WAIT_S=10
mapped() { run "$ANDROMEDA" windows --json | jq -e "[.. | objects | select(.app_id? == \"$APP\")] | length > 0" > /dev/null; }
logged() { grep -q "$1" "$OUT/viewer.log"; }
panel() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Viewer \
    -m org.freedesktop.Application.ActivateAction file.change-all "[]" '{}' > /dev/null
  sleep 0.7
}
# The button that saves has the focus: a choice is some steps before it.
choose() {
  for _ in $(seq "$1"); do run wtype -s 200 -M shift -k Tab -m shift; done
  run wtype -s 200 -k Return
  sleep 0.5
}
before=$(cd "$DOCS" && sha256sum ./*.pdf)
run env DBUS_SESSION_BUS_ADDRESS="$BUS" ANDROMEDA_PREVIEW_HELPER="$PREVIEW_HELPER" ANDROMEDA_LOG_LEVEL=debug "$VIEWER" "$DOCS" > "$OUT/viewer.log" 2>&1 &
wait_for "no Viewer window" mapped
wait_for "the first file does not show" logged "shown pdf page 1"
sleep 0.7

panel
forward() { for _ in $(seq "$1"); do run wtype -s 200 -k Tab; done; }
choose 6 # smaller
choose 5 # page numbers
choose 5 # from file to file, which keeps the focus
run wtype -s 200 -M shift -k Tab -m shift # to the first number
run wtype -s 200 -M ctrl -k a -m ctrl "AB-0009"
sleep 0.3
run grim "$OUT/0-numbers.png"
forward 6
choose 4 # the file's name
choose 3 # a watermark
run grim "$OUT/1-choices.png"
run wtype -s 200 -k Return
wait_for "the copies were not made" logged "3 copies made, 1 left out"
sleep 0.7
run grim "$OUT/2-left.png"
[[ $(ls "$DOCS/Copies" | tr '\n' ' ') == "April.pdf June.pdf May.pdf " ]] || fail "among the copies are: $(ls "$DOCS/Copies")"
for want in "April:0 1 9 AB- April Draft" "June:0 1 2 AB- Draft June" "May:0 1 3 AB- Draft May"; do
  has=$(written "$DOCS/Copies/${want%%:*}.pdf")
  [[ $has == "${want#*:}" ]] || fail "on ${want%%:*} is written: $has"
done
(( $(stat -c %s "$DOCS/Copies/April.pdf") * 4 < $(stat -c %s "$DOCS/April.pdf") )) || fail "the picture in April did not get smaller"

# Again, now with a password.
run wtype -s 200 -k Escape
sleep 0.5
panel
choose 2
run wtype -s 200 "open sesame"
sleep 0.3
run grim "$OUT/3-password.png"
run wtype -s 200 -k Return
wait_for "the copies with a password were not made" eval '[[ $(grep -c "3 copies made, 1 left out" "$OUT/viewer.log") == 2 ]]'
second=$(find "$DOCS" -mindepth 1 -maxdepth 1 -type d ! -name Copies)
[[ $(ls "$second" | wc -l) == 3 ]] || fail "the second copies are not in a folder of their own: $(ls "$DOCS")"
for file in "$second"/*.pdf; do
  grep -qa /Encrypt "$file" || fail "$file has no password"
done
! grep -q sesame "$OUT/viewer.log" || fail "the password is in the log"
[[ $(cd "$DOCS" && sha256sum ./*.pdf) == "$before" ]] || fail "a file itself changed"
echo "PASS One panel makes numbered, marked, smaller and locked copies of a folder of PDFs, and names the one it could not open"
