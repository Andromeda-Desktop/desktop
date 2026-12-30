#!/usr/bin/env bash
# A .desktop file in ~/Desktop that is not an installed app's shows what it is and asks before it starts; a copy of an
# installed app's entry starts at once. Shots in $OUT.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/desktop-file-question}
source "$(dirname "$0")/lib.sh"
POINTER=$ROOT/compositor/build-debug/tests/pointer-client

boot_headless 1
measured_at_scale_1
H=$RUNTIME/home
mkdir -p "$H/Desktop" "$H/.local/share/applications"
entry() { printf '[Desktop Entry]\nType=Application\nName=%s\nIcon=%s\nExec=touch %s\n' "$1" "$2" "$3"; }
entry Tool utilities-terminal "$RUNTIME/tool-started" > "$H/.local/share/applications/a-tool.desktop"
cp "$H/.local/share/applications/a-tool.desktop" "$H/Desktop/a-tool.desktop"
entry Invoice.pdf application-pdf "$RUNTIME/invoice-started" > "$H/Desktop/invoice.desktop"
chmod +x "$H/Desktop/invoice.desktop"
cat >> "$H/.config/andromeda/shell/config.toml" <<'CONFIG'

[desktop_icons]
enabled = true
start_corner = "top_right"
CONFIG

with_noctalia '
  fail() { echo "FAIL: $*"; exit 1; }
  tail -f /dev/null | "'"$POINTER"'" 1280 720 keyboard-only mod none hold > /dev/null &
  keyboard_bound() { [[ $(grep -c "keyboard: bound" "$OUT/noctalia.log") -gt $(grep -c "keyboard: released" "$OUT/noctalia.log") ]]; }
  WAIT_S=5 wait_for "the held keyboard did not bind" keyboard_bound
  "$NOCTALIA" msg status > /dev/null; "$ANDROMEDA" settle > /dev/null
  stable_grim "$OUT/rest.png"
  area=$("$ANDROMEDA" outputs --json | jq -c ".[0].usable_area")
  x=$(( $(jq -r ".x + .width" <<< "$area") - 16 - 48 ))
  top=$(jq -r .y <<< "$area")
  open_cell() { "'"$POINTER"'" 1280 720 move "$x" $(( top + 16 + 112 * $1 + 30 )) click 272 click 272 > /dev/null; }
  open_cell 0
  WAIT_S=5 wait_for "the copy of an installed entry did not start" test -e "'"$RUNTIME"'/tool-started"
  open_cell 1
  sleep 1 # real time: long enough for a program to have started.
  [[ ! -e "'"$RUNTIME"'/invoice-started" ]] || fail "a downloaded entry started without a question"
  "$NOCTALIA" msg status > /dev/null; "$ANDROMEDA" settle > /dev/null
  stable_grim "$OUT/question.png"
  # Down goes to the first choice, Start Program.
  "'"$POINTER"'" 1280 720 tap 108 tap 28 > /dev/null
  WAIT_S=5 wait_for "Start Program did not start it" test -e "'"$RUNTIME"'/invoice-started"
  rm "'"$RUNTIME"'/invoice-started"
  "$NOCTALIA" msg status > /dev/null; "$ANDROMEDA" settle > /dev/null
  stable_grim "$OUT/allowed.png"
  sleep 0.6 # real time: past the double-click time.
  open_cell 1
  WAIT_S=5 wait_for "an allowed entry asked again" test -e "'"$RUNTIME"'/invoice-started"
  echo "PASS: a desktop file that is no installed app asks once before it starts"
'
