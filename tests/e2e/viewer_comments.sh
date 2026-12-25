#!/usr/bin/env bash
# Viewer: a click on a mark that says something (a note, or a highlight with a comment from another app) reads it.
# Fails when:
#   - a click on the highlight does not bring its comment, whole (its length in the log),
#   - a second click on it asks again in place of putting it away, or a third one does not bring it back,
#   - a click on a mark without a comment brings one.
# Writes viewer.log and the pictures 1-comment.png, 2-closed.png and 3-turned.png to $OUT (default ./artifacts/viewer-comments).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/viewer-comments}
source "$(dirname "$0")/lib.sh"
VIEWER=${VIEWER:-$ROOT/apps/viewer/build/andromeda-viewer}
PREVIEW_HELPER=${PREVIEW_HELPER:-$ROOT/apps/viewer/build/subprojects/andromeda-preview/andromeda-preview-helper}
APP=dev.andromeda.Viewer
boot_headless 1

fail() { echo "FAIL: $*"; exit 1; }
FILE=$RUNTIME/home/docs/Review.pdf
mkdir -p "$(dirname "$FILE")"
# Both pages are one highlight; the one on page 1 has a comment.
python3 -I - "$FILE" <<'PY'
import sys
says = r"(Can we say this in one line?\nThe second half repeats the first.)"
text = b"BT /F1 18 Tf 72 700 Td (The trail leaves the road at the stone arch) Tj ET"
def highlight(more):
    return (f"<</Type/Annot/Subtype/Highlight/Rect[40 60 555 780]/QuadPoints[40 780 555 780 40 60 555 60]"
            f"/C[1 0.83 0]/F 4{more}>>").encode()
def page(annot):
    return (f"<</Type/Page/Parent 2 0 R/MediaBox[0 0 595 842]/Contents 5 0 R/Resources<</Font<</F1 6 0 R>>>>"
            f"/Annots[{annot} 0 R]>>").encode()
objects = [b"<</Type/Catalog/Pages 2 0 R>>", b"<</Type/Pages/Kids[3 0 R 4 0 R]/Count 2>>", page(7), page(8),
           b"<</Length %d>>stream\n%s\nendstream" % (len(text), text), b"<</Type/Font/Subtype/Type1/BaseFont/Helvetica>>",
           highlight(f"/T(Asha)/Contents{says}"), highlight("")]
out, places = b"%PDF-1.5\n", []
for number, body in enumerate(objects, 1):
    places.append(len(out))
    out += b"%d 0 obj%s\nendobj\n" % (number, body)
start = len(out)
out += b"xref\n0 %d\n0000000000 65535 f \n" % (len(objects) + 1) + b"".join(b"%010d 00000 n \n" % at for at in places)
out += b"trailer<</Size %d/Root 1 0 R>>\nstartxref\n%d\n%%%%EOF\n" % (len(objects) + 1, start)
open(sys.argv[1], "wb").write(out)
PY

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
WAIT_S=5
win() { run "$ANDROMEDA" windows --json | jq -c "[.. | objects | select(.app_id? == \"$APP\")][0] // empty"; }
mapped() { local w; w=$(win); [[ -n $w && $(jq .w <<< "$w") -gt 0 ]]; }
logged() { (($(grep -c "$1" "$OUT/viewer.log") >= ${2:-1})); }
action() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Viewer \
    -m org.freedesktop.Application.ActivateAction "$1" "[]" '{}' > /dev/null
}
pointer() { run "$ROOT/compositor/build-debug/tests/pointer-client" 1280 720 "$@" > /dev/null; }
# On the page, right of the sidebar. The pointer's clock starts anew with every call, so two clicks on one spot would
# count as a double click: each lands a little lower.
clicks=0
click() {
  local w
  w=$(win)
  clicks=$((clicks + 1))
  pointer move "$(jq '.x + (.w * 0.6 | floor)' <<< "$w")" "$(jq ".y + (.h * 0.5 | floor) + $clicks * 12" <<< "$w")" pause 200 press 272 pause 60 release 272
  sleep 0.8
}
SAYS="page 1: mark [0-9]* says 63 bytes"

run env DBUS_SESSION_BUS_ADDRESS="$BUS" ANDROMEDA_PREVIEW_HELPER="$PREVIEW_HELPER" ANDROMEDA_LOG_LEVEL=debug \
  "$VIEWER" "$FILE" > "$OUT/viewer.log" 2>&1 &
wait_for "no Viewer window" mapped
wait_for "the highlight of page 1 is not known" logged "page 1 has 1 marks"
click
wait_for "a click on the highlight did not bring its comment" logged "$SAYS"
run grim "$OUT/1-comment.png"
click
logged "$SAYS" 2 && fail "a second click brought the comment again"
run grim "$OUT/2-closed.png"
click
wait_for "a third click did not bring the comment back" logged "$SAYS" 2
action view.turn-right
sleep 0.5
click
wait_for "a click on the turned page did not bring the comment" logged "$SAYS" 3
run grim "$OUT/3-turned.png"
echo "PASS a click on a highlight reads its comment, and the next one puts it away"
pointer move 900 400 pause 100 # nothing is pressed; the keys go to the window
run wtype -k End
sleep 0.8
click
sleep 0.5
grep -q "page 2: mark" "$OUT/viewer.log" && fail "a highlight without a comment said something"
echo "PASS a highlight without a comment has nothing to read"
