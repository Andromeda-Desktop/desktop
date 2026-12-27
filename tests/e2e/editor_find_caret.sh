#!/usr/bin/env bash
# Text Editor: a click into the text while Find still searches a large file keeps the caret where the click put it.
# Fails when:
#   - what is typed after the click lands at the match instead of on the clicked line,
#   - without a click, Find does not go to the match.
# Writes editor.log, 1-clicked.png and 2-found.png to $OUT (default ./artifacts/editor-find-caret).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/editor-find-caret}
source "$(dirname "$0")/lib.sh"
EDITOR_APP=${EDITOR_APP:-$ROOT/apps/editor/build/andromeda-editor}
APP=dev.andromeda.TextEditor
mkdir -p "$OUT"
boot_headless 1
fail() { echo "FAIL: $*"; exit 1; }
# 30 MB with one match, at the end: the search takes longer than the way to the text.
FILE=$RUNTIME/home/large.txt
python3 -I - "$FILE" <<'PY'
import sys
with open(sys.argv[1], "w") as f:
    f.write("a plain line of words\n" * 1_400_000 + "the needle\n")
PY

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
WAIT_S=15
win() { run "$ANDROMEDA" windows --json | jq -c "[.. | objects | select(.app_id? == \"$APP\")][0] // empty"; }
mapped() { local w; w=$(win); [[ -n $w && $(jq .w <<< "$w") -gt 0 ]]; }
action() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/TextEditor \
    -m org.freedesktop.Application.ActivateAction "$1" "[]" '{}' > /dev/null
}
line_of() { grep -n -m1 "$1" "$FILE" | cut -d: -f1; }
typed() { grep -q "$1" "$FILE"; }

run env DBUS_SESSION_BUS_ADDRESS="$BUS" ANDROMEDA_LOG_LEVEL=debug "$EDITOR_APP" "$FILE" > "$OUT/editor.log" 2>&1 &
wait_for "no Editor window" mapped
run "$ANDROMEDA" settle > /dev/null

action edit.find
sleep 0.5
w=$(win)
run wtype needle
run "$ROOT/compositor/build-debug/tests/pointer-client" 1280 720 move "$(jq '.x + (.w / 2 | floor)' <<< "$w")" \
  "$(jq '.y + (.h / 2 | floor)' <<< "$w")" pause 40 press 272 pause 20 release 272 > /dev/null
sleep 2
run wtype CLICKED
sleep 0.5
run grim "$OUT/1-clicked.png"
action file.save
wait_for "the text typed after the click was not saved" typed CLICKED
[[ $(line_of CLICKED) -lt 100 ]] || fail "the caret went to line $(line_of CLICKED), away from the click"
echo "PASS the caret stays where the click put it"

action edit.find
sleep 0.5
run wtype needle
sleep 2
run wtype -k Escape
sleep 0.5
run wtype FOUND
sleep 0.5
run grim "$OUT/2-found.png"
action file.save
wait_for "the text typed at the match was not saved" typed FOUND
[[ $(line_of FOUND) -gt 1000000 ]] || fail "Find left the caret on line $(line_of FOUND)"
echo "PASS Find goes to the match"
