#!/usr/bin/env bash
# Viewer: a PDF as text that fits the window.
# Fails when:
#   - the text is not the page's own, without its number and with the end of a sentence that turns the page,
#   - search does not go to what it finds, or a mark over the end of a page is not made on both pages,
#   - the letters do not grow, or the text narrower than the window is not laid out again,
#   - going back to the pages loses the place, or the choice is not remembered with the document.
# Writes viewer.log and the pictures 1-text.png, 2-found.png, 3-marked.png and 4-pages.png to $OUT (default
# ./artifacts/viewer-flowing).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/viewer-flowing}
source "$(dirname "$0")/lib.sh"
VIEWER=${VIEWER:-$ROOT/apps/viewer/build/andromeda-viewer}
PREVIEW_HELPER=${PREVIEW_HELPER:-$ROOT/apps/viewer/build/subprojects/andromeda-preview/andromeda-preview-helper}
APP=dev.andromeda.Viewer
STATE=$RUNTIME/home/.local/state/andromeda/$APP/state.json
POINTER="$ROOT/compositor/build-debug/tests/pointer-client"
boot_headless 1

FILE="$RUNTIME/home/docs/Reading room.pdf"
mkdir -p "$(dirname "$FILE")"
python3 -I - "$FILE" <<'PY'
import sys
def stream(data):
    return f"<< /Length {len(data)} >>\nstream\n".encode() + data + b"\nendstream"
def lines(number, title, *said):
    body = f"BT /F 24 Tf 72 740 Td ({title}) Tj ET BT /F 12 Tf 72 700 Td 16 TL {' '.join(f'({line}) Tj T*' for line in said)} ET BT /F 9 Tf 290 40 Td ({number}) Tj ET"
    return stream(body.encode())
def page(contents):
    return f"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] /Contents {contents} 0 R /Resources << /Font << /F 9 0 R >> >> >>".encode()
objects = [b"<< /Type /Catalog /Pages 2 0 R >>", b"<< /Type /Pages /Count 3 /Kids [3 0 R 4 0 R 5 0 R] >>",
           page(6), page(7), page(8),
           lines(1, "The reading room", "The reading room opens at ten every day but Saturday. Asha keeps the key of", "the small door. On most days of the year it closes at"),
           stream(b"BT /F 12 Tf 72 740 Td 16 TL (six in the evening. Bikash brings the new books on the first day of each) Tj T* (month.) Tj ET BT /F 9 Tf 290 40 Td (2) Tj ET"),
           lines(3, "The garden", *["The garden behind the house is open to all, and nobody may smoke there."] * 30),
           b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>"]
out, at = bytearray(b"%PDF-1.6\n"), []
for i, body in enumerate(objects):
    at.append(len(out))
    out += f"{i + 1} 0 obj\n".encode() + body + b"\nendobj\n"
table = len(out)
out += f"xref\n0 {len(at) + 1}\n0000000000 65535 f \n".encode() + b"".join(b"%010d 00000 n \n" % a for a in at)
out += f"trailer\n<< /Size {len(at) + 1} /Root 1 0 R >>\nstartxref\n{table}\n%%EOF\n".encode()
open(sys.argv[1], "wb").write(out)
PY

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
WAIT_S=8
mapped() { run "$ANDROMEDA" windows --json | jq -e "[.. | objects | select(.app_id? == \"$APP\")] | length > 0" > /dev/null; }
logged() { grep -q "$1" "$OUT/viewer.log"; }
times() { [[ $(grep -c "$1" "$OUT/viewer.log") -ge $2 ]]; }
held() { jq -e --arg path "$FILE" ".viewer.documents[] | select(.path == \$path) | $1" "$STATE" > /dev/null; }
action() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Viewer \
    -m org.freedesktop.Application.ActivateAction "$1" "[]" '{}' > /dev/null
}
open_viewer() {
  : > "$OUT/viewer.log"
  spawn env DBUS_SESSION_BUS_ADDRESS="$BUS" ANDROMEDA_PREVIEW_HELPER="$PREVIEW_HELPER" ANDROMEDA_LOG_LEVEL=debug \
    "$VIEWER" "$FILE" >> "$OUT/viewer.log" 2>&1
  VIEWER_PID=$!
  wait_for "no Viewer window" mapped
}
ended() { ! kill -0 "$VIEWER_PID" 2> /dev/null; }
gone() { ! mapped; }
open_viewer
wait_for "page 1 was not rendered" logged "shown pdf page 1"

action view.text
wait_for "the text did not show" logged "the text fits the window"
sleep 1
run grim "$OUT/1-text.png"
# Title and paragraph, the end of the sentence from page 2 and no page number.
want="The reading room
The reading room opens at ten every day but Saturday. Asha keeps the key of the small door. On most days of the year it closes at six in the evening. Bikash brings the new books on the first day of each month."
action edit.select-all
action edit.copy
wait_for "the text of the page is not what it says" logged "copied ${#want} bytes"

run "$POINTER" 1280 800 move 700 220 pause 100 click 273 pause 200 # in the paragraph: its menu
run wtype -k Down -k Down -k Return # Copy, Highlight
wait_for "the words of page 1 were not marked" logged "annotated page 1 kind 1"
wait_for "the words that end on page 2 were not marked there" logged "annotated page 2 kind 1"
wait_for "the mark of page 2 is not known" logged "page 2 has 1 marks"
sleep 0.3
run grim "$OUT/3-marked.png"

action edit.find
sleep 0.2
run wtype "garden"
wait_for "what is searched for was not gone to" logged "shown hit page 3"
sleep 0.8
run grim "$OUT/2-found.png"
run wtype -k Escape -s 100 -k Escape
run "$POINTER" 1280 800 move 700 220 pause 100 click 272 pause 100 # the keys are the text's again
run wtype -k End
wait_for "the view did not go along" held ".page == 2 and .flowing"

action view.zoom-in
wait_for "the letters did not grow" jq -e '.viewer."text-size" == 1' "$STATE"
action view.text
wait_for "the pages did not come back" logged "the pages as they are"
wait_for "the place was lost" held '.page == 2 and (.flowing | not)'
sleep 0.5
run grim "$OUT/4-pages.png"

action view.text
wait_for "the text did not show again" times "the text fits the window" 2
wait_for "the text is not remembered" held ".flowing and .page == 2"
kill "$VIEWER_PID"
wait_for "Viewer did not end" ended
wait_for "the window did not go" gone
open_viewer
sleep 1.5
action edit.select-all
action edit.copy
wait_for "the text is not where it was left" logged "copied 2170 bytes" # page 3
echo "PASS a PDF shows as text that fits the window, is searched and marked in it, and keeps its place"
