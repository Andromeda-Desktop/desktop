#!/usr/bin/env bash
# Alarms in the Time app over the real shell, at scale 2: one is typed in the form, Undo takes it back, its switch turns
# it off, a press on its row opens it to change or delete it, and one that another program sets shows at once. Ringing is
# tested by alarm.sh. Shots and logs go to $OUT.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/time-alarms}
source "$(dirname "$0")/lib.sh"
TIME=${TIME:-$ROOT/apps/time/build/andromeda-time}
[[ -x $TIME ]] || { echo "skip: no $TIME"; exit 77; }
H=$RUNTIME/home
mkdir -p "$H/.config/andromeda"
boot_headless 1
printf '\n[output.HEADLESS-1]\nmode = "2880x1800@60"\nscale = 2\n' >> "$RUNTIME/andromeda.toml"

export POINTER=${POINTER:-$ROOT/compositor/build-debug/tests/pointer-client}
export TIME H
with_noctalia '
  WAIT_S=10
  fail() { echo "FAIL: $*" >&2; "$NOCTALIA" msg alarm-status >&2 || true; exit 1; }
  shot() { sleep 0.7; settle_shell; grim "$OUT/$1.png"; }
  set_to() { "$NOCTALIA" msg alarm-status | jq -e "map([.time, .name, .on, (.days | length)] | join(\" \")) == $1" > /dev/null; }
  "$ANDROMEDA" msg config-reload > /dev/null
  scale_is_2() { "$ANDROMEDA" outputs --json | jq -e ".[0].scale == 2" > /dev/null; }
  wait_for "the output did not take scale 2" scale_is_2
  "$NOCTALIA" msg config-set dock.enabled false > /dev/null || true
  "$NOCTALIA" msg theme-mode-set light > /dev/null

  HOME="$H" XDG_CONFIG_HOME="$H/.config" LC_ALL=C.UTF-8 ANDROMEDA_LOG_LEVEL=debug "$TIME" > "$OUT/time.log" 2>&1 &
  app=$!
  wait_for "Time drew no first frame" grep -q "first frame" "$OUT/time.log"
  wait_for "Time did not follow the light scheme" grep -q "scheme light" "$OUT/time.log"
  wait_for "the alarms did not arrive" grep -q "0 alarms" "$OUT/time.log"

  # Typed: the form opens on its time. One keyboard for the line, given time to load its keymap (app_reconnect.sh).
  wtype -s 200 -M ctrl -k 4 -m ctrl
  shot empty-light
  wtype -s 200 -M ctrl -k n -m ctrl -s 500 -d 10 "6:30am"
  shot form-light
  wtype -s 200 -k Return
  wait_for "the form set no alarm" set_to "[\"06:30  true 0\"]"
  wtype -s 200 -M ctrl -k z -m ctrl
  wait_for "undo left the alarm" set_to "[]"

  # Another program sets one.
  "$NOCTALIA" msg alarm-set 6:30 sun-fri Wake up > /dev/null
  "$NOCTALIA" msg alarm-set 9:30 sat Slow Saturday > /dev/null
  wait_for "the alarms of another program did not show" grep -q "2 alarms" "$OUT/time.log"
  shot page-light

  read -r wx wy < <("$ANDROMEDA" windows --json | jq -r ".[] | select(.app_id == \"dev.andromeda.Time\") | \"\(.x) \(.y)\"")
  # Where the app says that the switch of the first alarm is; the row left of it opens the form.
  read -r sx sy < <(grep -o "alarm switch at .*" "$OUT/time.log" | tail -1 | tr -c "0-9\n" " ")
  press() { "$POINTER" 1440 900 move "$1" "$2" pause 300 click 272 pause 200 > /dev/null; }
  press $((wx + sx)) $((wy + sy))
  wait_for "the switch did not turn it off" set_to "[\"06:30 Wake up false 6\", \"09:30 Slow Saturday true 1\"]"
  shot off-light
  press $((wx + sx - 300)) $((wy + sy))
  shot change-light
  wtype -s 300 -d 10 "7:15"
  shot changed-light
  wtype -s 200 -k Return
  wait_for "the change was not saved" set_to "[\"07:15 Wake up true 6\", \"09:30 Slow Saturday true 1\"]"
  "$NOCTALIA" msg theme-mode-set dark > /dev/null
  wait_for "Time did not follow the dark scheme" grep -q "scheme dark" "$OUT/time.log"
  shot page-dark
  kill "$app"
'
echo "PASS; artifacts: $OUT"
