#!/usr/bin/env bash
# Viewer: a page of lines and boxes that has no fields is filled in like a form, and made into one.
# Fails when:
#   - Sign does not show the places of the page, or shows any on a letter,
#   - Tab does not go through them, or an answer does not go into the file,
#   - undo leaves anything of a place that was filled in,
#   - a copy that is opened again does not go on where it stopped,
#   - "Make a Form" misses a place, or a box cannot be drawn, named, moved and taken away,
#   - the finished form lacks a box or still offers places.
# Writes viewer-*.log and the pictures 1-places.png, 2-boxes.png and 3-named.png to $OUT (default ./artifacts/viewer-new-form).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/viewer-new-form}
source "$(dirname "$0")/lib.sh"
VIEWER=${VIEWER:-$ROOT/apps/viewer/build/andromeda-viewer}
PREVIEW_HELPER=${PREVIEW_HELPER:-$ROOT/apps/viewer/build/subprojects/andromeda-preview/andromeda-preview-helper}
APP=dev.andromeda.Viewer
boot_headless 1

fail() { echo "FAIL: $*"; exit 1; }
DOCS=$RUNTIME/home/docs
COPIES=$RUNTIME/home/copies
mkdir -p "$DOCS" "$COPIES"
# Two lines to write on, two boxes to tick and a line for a signature; and a letter that wants nothing.
python3 -I - "$DOCS" <<'PY'
import sys
def write(name, content):
    objects = ["<< /Type /Catalog /Pages 2 0 R >>", "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
               "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] /Contents 4 0 R /Resources << /Font << /F1 5 0 R >> >> >>",
               f"<< /Length {len(content)} >>\nstream\n{content}\nendstream",
               "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding >>"]
    out, at = b"%PDF-1.6\n", []
    for i, body in enumerate(objects):
        at.append(len(out))
        out += f"{i + 1} 0 obj\n{body}\nendobj\n".encode()
    table = len(out)
    out += f"xref\n0 {len(at) + 1}\n0000000000 65535 f \n".encode() + b"".join(b"%010d 00000 n \n" % a for a in at)
    out += f"trailer\n<< /Size {len(at) + 1} /Root 1 0 R >>\nstartxref\n{table}\n%%EOF\n".encode()
    open(f"{sys.argv[1]}/{name}.pdf", "wb").write(out)
text = lambda x, y, words: f"BT /F1 12 Tf {x} {y} Td ({words}) Tj ET "
write("Walk", text(60, 780, "Name:") + "0.8 w 120 777 m 400 777 l S " + text(60, 750, "Village:") + "120 747 m 400 747 l S "
      + "60 716 11 11 re S " + text(78, 718, "I can drive") + "220 716 11 11 re S " + text(238, 718, "I can cook")
      + text(60, 80, "Signature: ........................................"))
write("Letter", text(60, 780, "Dear Asha,") + text(60, 750, "thank you for the walk on Saturday.") + text(60, 720, "Bikash"))
PY

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
DBUS_SESSION_BUS_ADDRESS=$BUS python3 "$ROOT/tests/e2e/mock_save_portal.py" "$COPIES" > "$OUT/portal.log" 2>&1 &
WAIT_S=5
wait_for "the mock portal did not start" grep -q ready "$OUT/portal.log"
win() { run "$ANDROMEDA" windows --json | jq -c "[.. | objects | select(.app_id? == \"$APP\")][0]"; }
mapped() { [[ $(win) != null ]]; }
unmapped() { ! mapped; }
logged() { grep -q "$2" "$OUT/viewer-$1.log"; }
filled() { [[ $(grep -o "form: [0-9]* of [0-9]* filled in" "$OUT/viewer-$1.log" | tail -1) == "form: $2 of $3 filled in" ]]; }
changed() { [[ $(grep -c "change [0-9]* on" "$OUT/viewer-$1.log") -ge $2 ]]; }
action() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Viewer \
    -m org.freedesktop.Application.ActivateAction "$1" "[]" '{}' > /dev/null
}
pointer() { run "$ROOT/compositor/build-debug/tests/pointer-client" 1280 720 "$@" > /dev/null; }
start() { # name file
  run env DBUS_SESSION_BUS_ADDRESS="$BUS" ANDROMEDA_PREVIEW_HELPER="$PREVIEW_HELPER" ANDROMEDA_LOG_LEVEL=debug \
    "$VIEWER" "$2" > "$OUT/viewer-$1.log" 2>&1 &
  wait_for "no Viewer window ($1)" mapped
  wait_for "page 1 was not rendered ($1)" logged "$1" "shown pdf page 1"
}
finish() {
  action window.close
  wait_for "the window did not close" unmapped
}
# The names of the fields in a file, and what the text ones hold.
holds() { # file what
  python3 -I - "$1" "$2" <<'PY'
import re, sys, zlib
data = open(sys.argv[1], "rb").read()
parts = [data]
for m in re.finditer(rb"stream\r?\n", data):
    try:
        parts.append(zlib.decompressobj().decompress(data[m.end():]))
    except zlib.error:
        pass
want = sys.argv[2]
forms = {want.encode(), want.encode("utf-16-be").hex().encode(), want.encode("utf-16-be").hex().upper().encode(), want.encode("utf-16-be")}
sys.exit(0 if any(f in p for f in forms for p in parts) else 1)
PY
}

start letter "$DOCS/Letter.pdf"
action tool.sign
sleep 1
logged letter "places to fill in" && fail "a letter was taken for a form"
finish

start walk "$DOCS/Walk.pdf"
logged walk "places to fill in" && fail "the places show while the page is only read"
action tool.sign
wait_for "the places of the page were not found" logged walk "page 1 has 5 places to fill in"
wait_for "the questions are not counted" filled walk 0 3
run grim "$OUT/1-places.png"
run wtype -k Tab "Asha Rai" -k Tab "काठमाडौं" -k Tab -s 200 -k space
wait_for "the answers are not in the file" filled walk 2 3
wait_for "the tick is not in the file" changed walk 3
action edit.undo
action edit.undo
wait_for "undo did not take the village back" filled walk 1 3
action edit.redo
wait_for "redo did not bring it again" filled walk 2 3
action file.save-copy
sleep 1.5
run wtype -k Return
copy="$COPIES/Walk copy.pdf"
wait_for "the copy was not saved" test -s "$copy"
finish
holds "$copy" "Asha Rai" || fail "the copy lacks an answer"
holds "$copy" "Village" || fail "the field is not called what the page calls it"

start again "$copy"
action tool.sign
wait_for "the other places are not offered when the copy is opened" logged again "page 1 has 3 places to fill in"
wait_for "the copy does not go on where it stopped" filled again 2 3
finish

start make "$DOCS/Walk.pdf"
action form.make
wait_for "the places did not become boxes" logged make "a form with 5 boxes"
sleep 0.5
run grim "$OUT/2-boxes.png"
# One is drawn on the empty part of the page, named, moved, and the box before it taken away.
w=$(win)
X=$(jq '.x + (.w * 0.5 | floor)' <<< "$w")
Y=$(jq '.y + (.h * 0.55 | floor)' <<< "$w")
pointer move "$X" "$Y" pause 200 press 272 pause 60 move $((X + 90)) $((Y + 12)) pause 60 move $((X + 180)) $((Y + 24)) pause 200 release 272
wait_for "no box was drawn" filled make 0 4
sleep 0.5
run wtype -k Return "Phone" -k Return
wait_for "the box was not named" changed make 3
sleep 0.5
run grim "$OUT/3-named.png"
run wtype -k Right
wait_for "the box did not move" changed make 4
sleep 0.5
run wtype -M shift -k Tab -m shift -s 200 -k Delete
wait_for "a box was not taken away" changed make 5
action tool.sign
sleep 0.5
action file.save-copy
sleep 1.5
run wtype -k Return
copy="$COPIES/Walk copy 2.pdf"
[[ -s $copy ]] || copy="$COPIES/Walk copy.pdf"
wait_for "the form was not saved" holds "$copy" "Phone"
finish

start form "$copy"
wait_for "the form does not have its boxes" logged form "a form with 5 boxes"
action tool.sign
sleep 1
logged form "places to fill in" && fail "a finished form still offers places"
echo "PASS a page without fields is filled in, and made into a form"
