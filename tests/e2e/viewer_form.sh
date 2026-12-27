#!/usr/bin/env bash
# Viewer: a form is filled in with the keyboard alone, and saved as a copy.
# Fails when:
#   - Tab does not go from box to box, or a letter typed right after it lands in the box before,
#   - Nepali letters do not go into the file,
#   - undo does not take the last answer back,
#   - a value the form refuses is taken,
#   - Return in "Save a copy" does not save, the copy lacks an answer, or closing asks to save again.
# Writes viewer-*.log and the pictures 1-filled.png and 2-copy.png to $OUT (default ./artifacts/viewer-form).
set -euo pipefail
export LC_ALL=C.UTF-8 # wtype reads its words in this charset
OUT=${OUT:-$(pwd)/artifacts/viewer-form}
source "$(dirname "$0")/lib.sh"
VIEWER=${VIEWER:-$ROOT/apps/viewer/build/andromeda-viewer}
PREVIEW_HELPER=${PREVIEW_HELPER:-$ROOT/apps/viewer/build/subprojects/andromeda-preview/andromeda-preview-helper}
APP=dev.andromeda.Viewer
boot_headless 1

fail() { echo "FAIL: $*"; exit 1; }
FILE=$RUNTIME/home/docs/Membership.pdf
COPIES=$RUNTIME/home/copies
mkdir -p "$(dirname "$FILE")" "$COPIES"
# Name, Place, a box to tick, and People, which takes a number only.
python3 -I - "$FILE" <<'PY'
import sys
objects = ["<< /Type /Catalog /Pages 2 0 R /AcroForm << /Fields [4 0 R 5 0 R 6 0 R 7 0 R] /DA (/Helv 12 Tf 0 g) /DR << /Font << /Helv 8 0 R >> >> >> >>",
           "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
           "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] /Resources << >> /Annots [4 0 R 5 0 R 6 0 R 7 0 R] >>"]
box = "<< /Type /Annot /Subtype /Widget /F 4 /P 3 0 R /DA (/Helv 12 Tf 0 g) /Rect [60 {} {} {}] {} >>"
objects += [box.format(700, 400, 726, "/FT /Tx /T (name)"), box.format(650, 400, 676, "/FT /Tx /T (place)"),
            box.format(600, 76, 616, "/FT /Btn /T (walks) /MK << /CA (4) >>"),
            box.format(550, 400, 576, "/FT /Tx /T (people) /AA << /F << /S /JavaScript /JS (AFNumber_Format\\(0, 0, 0, 0, \"\", true\\);) >> >>"),
            "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>"]
out, at = b"%PDF-1.6\n", []
for i, body in enumerate(objects):
    at.append(len(out))
    out += f"{i + 1} 0 obj\n{body}\nendobj\n".encode()
table = len(out)
out += f"xref\n0 {len(at) + 1}\n0000000000 65535 f \n".encode() + b"".join(b"%010d 00000 n \n" % a for a in at)
out += f"trailer\n<< /Size {len(at) + 1} /Root 1 0 R >>\nstartxref\n{table}\n%%EOF\n".encode()
open(sys.argv[1], "wb").write(out)
PY

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
DBUS_SESSION_BUS_ADDRESS=$BUS python3 "$ROOT/tests/e2e/mock_save_portal.py" "$COPIES" > "$OUT/portal.log" 2>&1 &
WAIT_S=5
wait_for "the mock portal did not start" grep -q ready "$OUT/portal.log"
mapped() { run "$ANDROMEDA" windows --json | jq -e "[.. | objects | select(.app_id? == \"$APP\")] | length > 0" > /dev/null; }
unmapped() { ! mapped; }
logged() { grep -q "$2" "$OUT/viewer-$1.log"; }
newest() { [[ $(grep -o "form: [0-9]* of [0-9]* filled in" "$OUT/viewer-$1.log" | tail -1) == "form: $2 of 3 filled in" ]]; }
action() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Viewer \
    -m org.freedesktop.Application.ActivateAction "$1" "[]" '{}' > /dev/null
}
start() { # name file
  run env DBUS_SESSION_BUS_ADDRESS="$BUS" ANDROMEDA_PREVIEW_HELPER="$PREVIEW_HELPER" ANDROMEDA_LOG_LEVEL=debug \
    "$VIEWER" "$2" > "$OUT/viewer-$1.log" 2>&1 &
  wait_for "no Viewer window ($1)" mapped
  wait_for "page 1 was not rendered ($1)" logged "$1" "shown pdf page 1"
}
start form "$FILE"
wait_for "the form was not seen" newest form 0

action tool.sign
sleep 0.5
run wtype -k Tab "Asha Rai" -k Tab "काठमाडौं" -k Tab -s 200 -k space -s 200 -k Tab "four" -k Return
wait_for "the two answers are not in the file" newest form 2
wait_for "the form took a word for a number" logged form "change 26 refused"
run wtype -s 200 "4" -k Return # the box is open again, with what was typed picked out
wait_for "the number is not in the file" newest form 3
sleep 0.5
run grim "$OUT/1-filled.png"
action edit.undo
wait_for "undo did not take the number back" newest form 2
action edit.redo
wait_for "redo did not bring it again" newest form 3

action file.save-copy
sleep 1.5
run grim "$OUT/2-copy.png"
run wtype -k Return
copy="$COPIES/Membership copy.pdf"
wait_for "Return did not save the copy" test -s "$copy"
action window.close # the copy holds it all: closing asks nothing
wait_for "the window did not close" unmapped
cmp -s "$FILE" "$copy" && fail "the document itself was changed"
start copy "$copy"
wait_for "the copy lacks an answer" newest copy 3
echo "PASS a form is filled in by keyboard and saved as a copy"
