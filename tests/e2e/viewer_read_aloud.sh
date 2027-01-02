#!/usr/bin/env bash
# Viewer: a PDF is read aloud, page after page, by keyboard.
# Fails when:
#   - a sentence that goes on over the page is cut there, the number at the foot of a page is read, or a scan is passed over,
#   - Space does not pause it, the arrows do not go by sentence, or Escape does not end it,
#   - words marked on the page stay there when it has ended,
#   - without a voice none is offered, or it does not begin by itself once that is downloaded.
# Writes viewer.log, voice.log and the pictures 1-reading.png, 2-over.png, 3-offer.png, 4-text.png and 5-text-read.png to $OUT (default
# ./artifacts/viewer-read-aloud).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/viewer-read-aloud}
source "$(dirname "$0")/lib.sh"
APP=dev.andromeda.Viewer
boot_headless 1

fail() { echo "FAIL: $*"; exit 1; }
FILE="$RUNTIME/home/docs/Reading room.pdf"
mkdir -p "$(dirname "$FILE")"
python3 -I - "$FILE" <<'PY'
import sys
def stream(head, data):
    return f"<< {head} /Length {len(data)} >>\nstream\n".encode() + data + b"\nendstream"
def lines(number, *said):
    body = f"BT /F 14 Tf 72 740 Td 20 TL {' '.join(f'({line}) Tj T*' for line in said)} ET BT /F 9 Tf 290 40 Td ({number}) Tj ET"
    return stream("", body.encode())
def page(contents):
    return f"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] /Contents {contents} 0 R /Resources << /Font << /F 11 0 R >> /XObject << /A 12 0 R >> >> >>".encode()
grey = bytes(40 if 20 < x < 180 and y % 24 < 9 and x % 11 < 8 else 225 for y in range(280) for x in range(200))
objects = [b"<< /Type /Catalog /Pages 2 0 R >>", b"<< /Type /Pages /Count 4 /Kids [3 0 R 4 0 R 5 0 R 6 0 R] >>",
           page(7), page(8), page(9), page(10),
           lines(1, "The reading room opens at ten. Asha keeps the key of the", "small door. On most days of the year it closes at"),
           lines(2, "six in the evening. Bikash brings the new books on the", "first day of each month."),
           stream("", b"q 595 0 0 842 0 0 cm /A Do Q"),
           lines(4, "Nobody may smoke here. The garden is open to all."),
           b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>",
           stream("/Type /XObject /Subtype /Image /BitsPerComponent 8 /Width 200 /Height 280 /ColorSpace /DeviceGray", grey)]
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
DBUS_SESSION_BUS_ADDRESS=$BUS python3 "$ROOT/tests/e2e/mock_picture_text.py" > "$OUT/text.log" 2>&1 &
wait_for "the text service did not start" grep -q ready "$OUT/text.log"
voice() {
  [[ -z ${VOICE_PID:-} ]] || { kill "$VOICE_PID"; wait "$VOICE_PID" 2> /dev/null || true; }
  : > "$OUT/voice.log"
  DBUS_SESSION_BUS_ADDRESS=$BUS python3 "$ROOT/tests/e2e/mock_voice.py" "$OUT/voice.log" "$1" "$2" > "$OUT/voice.out" 2>&1 &
  VOICE_PID=$!
  wait_for "the voice did not start" grep -q ready "$OUT/voice.out"
}
mapped() { run "$ANDROMEDA" windows --json | jq -e "[.. | objects | select(.app_id? == \"$APP\")] | length > 0" > /dev/null; }
logged() { grep -q "$1" "$OUT/viewer.log"; }
said() { grep -qx "$1" "$OUT/voice.log"; }
action() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Viewer \
    -m org.freedesktop.Application.ActivateAction "$1" "[]" '{}' > /dev/null
}
voice emma:en:ready 150
run env DBUS_SESSION_BUS_ADDRESS="$BUS" ANDROMEDA_PREVIEW_HELPER="$PREVIEW_HELPER" ANDROMEDA_LOG_LEVEL=debug \
  "$VIEWER" "$FILE" > "$OUT/viewer.log" 2>&1 &
wait_for "no Viewer window" mapped
wait_for "page 1 was not rendered" logged "shown pdf page 1"
sleep 0.5
# Once two pictures in a row are the same: the window opens more slowly where drawing is slow.
for _ in {1..40}; do
  run "$ANDROMEDA" settle > /dev/null
  run grim "$OUT/0-before.png"
  sleep 0.3
  run grim "$OUT/0-again.png"
  cmp -s "$OUT/0-before.png" "$OUT/0-again.png" && break
done

action view.read-aloud
wait_for "the first sentence was not read" said "Sentence The reading room opens at ten."
wait_for "it did not go on" said "Sentence Asha keeps the key of the small door."
run wtype -s 200 -k space
wait_for "Space did not pause it" said "Pause"
sleep 0.4
run grim "$OUT/1-reading.png"
run wtype -s 200 -k Right
wait_for "the right arrow did not go on by a sentence" said "Skip 1"
wait_for "it reads on after that" said "Resume"
wait_for "the sentence was cut at the end of the page" said "Sentence On most days of the year it closes at six in the evening."
run wtype -s 200 -k Left
wait_for "the left arrow did not go back by a sentence" said "Skip -1"
wait_for "the words of the scan were not read" grep -q "^Sentence Rent" "$OUT/voice.log"
wait_for "it did not go on after the scan" said "Sentence Nobody may smoke here."
wait_for "it did not end" eval '[[ $(tail -1 "$OUT/voice.log") == Done ]] && grep -q "The garden is open to all" "$OUT/voice.log"'
grep -Eq '^Sentence [0-9]' "$OUT/voice.log" && fail "the number of a page was read"
run wtype -s 200 -k Home
sleep 1
run grim "$OUT/2-over.png"
edge=$(run "$ANDROMEDA" windows --json | jq -r '.[] | select(.app_id == "dev.andromeda.Viewer") | .x + .w - 30')
python3 - "$OUT/0-before.png" "$OUT/2-over.png" "$edge" <<'PY' || fail "something of it stayed in the window"
import sys
from PIL import Image, ImageChops
# Without the scrollbar at the edge, which may still show.
a, b = (Image.open(p).convert("RGB").crop((0, 0, int(sys.argv[3]), 720)) for p in sys.argv[1:3])
box = ImageChops.difference(a, b).point(lambda v: 255 if v > 24 else 0).getbbox()
sys.exit(box is not None)
PY
echo "PASS a PDF is read aloud over its pages and a scan, and leaves nothing behind"

action view.read-aloud
wait_for "it did not begin again" eval '[[ $(grep -c "^Speak" "$OUT/voice.log") -gt 2 ]]'
sleep 0.3
run wtype -s 200 -k Escape
wait_for "Escape did not end it" eval '[[ $(tail -1 "$OUT/voice.log") == Stop ]]'
echo "PASS Escape ends it"

action view.text
sleep 0.8
run grim "$OUT/4-text.png"
: > "$OUT/voice.log"
action view.read-aloud
wait_for "the text that fits the window was not read" said "Sentence The reading room opens at ten."
run wtype -s 200 -k space
sleep 0.4
run grim "$OUT/5-text-read.png"
python3 - "$OUT/4-text.png" "$OUT/5-text-read.png" <<'PY' || fail "the words are not marked in the text that fits the window"
import sys
from PIL import Image, ImageChops
a, b = (Image.open(p).convert("RGB").crop((260, 60, 1250, 300)) for p in sys.argv[1:])
sys.exit(ImageChops.difference(a, b).getbbox() is None)
PY
run wtype -s 200 -k Escape
action view.text
echo "PASS the text that fits the window is read and marked too"

voice emma:en:absent 150
action view.read-aloud
sleep 0.8
run grim "$OUT/3-offer.png"
said "Download emma" && fail "a voice was downloaded without being asked for"
run wtype -s 200 -k Return
wait_for "the voice was not downloaded" said "Download emma"
wait_for "it did not begin once the voice was there" said "Sentence The reading room opens at ten."
echo "PASS a voice is offered where there is none, and then it reads"
