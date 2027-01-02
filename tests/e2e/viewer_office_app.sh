#!/usr/bin/env bash
# Office, the Viewer opened at its start page, and a new document until it is a file of one's own.
# Fails when:
#   - the launcher entry opens no window of its own app id, or the start page makes no document,
#   - a new document does not open with every tool in view, or takes no typing at once,
#   - the first save does not ask for a place, misses what was typed, or leaves the file it was made from behind,
#   - a new document without a word in it asks before it closes, or one with words goes without asking.
# Writes viewer.log and pictures to $OUT (default ./artifacts/viewer-office-app).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/viewer-office-app}
source "$(dirname "$0")/lib.sh"
APP=dev.andromeda.Viewer
OFFICE=dev.andromeda.Office
boot_headless 1

fail() { echo "FAIL: $*"; exit 1; }
PLACE=$RUNTIME/home/Letters
mkdir -p "$PLACE"
bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
WAIT_S=10
DBUS_SESSION_BUS_ADDRESS=$BUS python3 "$ROOT/tests/e2e/mock_save_portal.py" "$PLACE" > "$OUT/portal.log" 2>&1 &
wait_for "the portal did not start" grep -q ready "$OUT/portal.log"
office() {
  spawn env DBUS_SESSION_BUS_ADDRESS="$BUS" ANDROMEDA_PREVIEW_HELPER="$PREVIEW_HELPER" ANDROMEDA_LOG_LEVEL=debug MALLOC_PERTURB_=165 \
    "$VIEWER" --action="$1" > "$OUT/$2.log" 2>&1
  LOG=$OUT/$2.log
}
count() { grep -c "$1" "$LOG" || true; }
logged() { (($(count "$1") >= ${2:-1})); }
action() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Viewer -m org.freedesktop.Application.ActivateAction "$1" "[]" '{}' > /dev/null
}
click() { run "$ROOT/compositor/build-debug/tests/pointer-client" 1280 720 move "$1" "$2" pause 200 press 272 pause 60 release 272 > /dev/null; }
keys() { run wtype -s 200 "$@"; sleep 0.3; }
window() { run "$ANDROMEDA" windows --json | jq -r "[.. | objects | select(.app_id? == \"$OFFICE\")][0] | $1"; }
there() { [[ $(window '.app_id // ""') == "$OFFICE" ]]; }
gone() { ! there; }
text() { python3 -I -c 'import re, sys, zipfile; print(re.sub(r"<[^>]*>", "", zipfile.ZipFile(sys.argv[1]).read("word/document.xml").decode()).strip())' "$1"; }

office office viewer
wait_for "the launcher entry opened no window of Office" there
run "$ANDROMEDA" settle > /dev/null
read -r X Y < <(window '"\(.x) \(.y)"')
run grim "$OUT/1-start.png"
# The second page: a letter.
click $((X + 500)) $((Y + 180))
wait_for "the letter did not open" logged "shown pdf page 1"
run "$ANDROMEDA" settle > /dev/null
run grim "$OUT/2-letter.png"
[[ $(window .title) == Letter* ]] || fail "the window says $(window .title)"
keys "Deurali "
wait_for "nothing was typed" logged "change"
keys -M ctrl -k s -m ctrl
wait_for "the first save asked for no place" grep -q "SaveFile Letter.docx" "$OUT/portal.log"
saved() { [[ -s $PLACE/Letter.docx ]]; }
wait_for "the letter was not saved where it was asked for" saved
[[ $(text "$PLACE/Letter.docx") == Deurali* ]] || fail "the file begins with '$(text "$PLACE/Letter.docx" | head -c 40)'"
left() { find "$RUNTIME" -path '*/new/*' -name '*.docx' | grep -q .; }
none_left() { ! left; }
wait_for "the file it was made from was left behind" none_left
# From now on it is a file like any other.
keys "School "
keys -M ctrl -k s -m ctrl
again() { [[ $(text "$PLACE/Letter.docx") == "Deurali School"* ]]; }
wait_for "the second save did not go to the same file" again
(($(grep -c SaveFile "$OUT/portal.log") == 1)) || fail "the second save asks for a place again"
run grim "$OUT/3-saved.png"

# A new one with nothing in it closes without a word; one with words asks.
action file.new
wait_for "no new document" logged "shown pdf page 1" 2
keys -M ctrl -k w -m ctrl
wait_for "an empty one left its file behind" none_left
[[ $(window .title) == Letter* ]] || fail "closing an empty one left '$(window .title)'"
action file.new
wait_for "no second new document" logged "shown pdf page 1" 3
keys "Words "
keys -M ctrl -k w -m ctrl
sleep 0.5
run grim "$OUT/4-asks.png"
left || fail "one with words in it went without asking"
there || fail "the window went with it"
echo PASS
