#!/usr/bin/env bash
# Timers in the Time app over the real shell, at scale 2: one that another program starts shows at once, its buttons
# pause it, resume it, add a minute and stop it, and the page starts one by itself. The bar and ringing are tested by
# timer.sh. Shots and logs go to $OUT.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/time-timers}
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
  fail() { echo "FAIL: $*" >&2; "$NOCTALIA" msg timer-status >&2 || true; exit 1; }
  shot() { sleep 0.7; settle_shell; grim "$OUT/$1.png"; }
  timers_are() { "$NOCTALIA" msg timer-status | jq -e "map(.name + \":\" + .state) | join(\",\") == \"$1\"" > /dev/null; }
  "$ANDROMEDA" msg config-reload > /dev/null
  scale_is_2() { "$ANDROMEDA" outputs --json | jq -e ".[0].scale == 2" > /dev/null; }
  wait_for "the output did not take scale 2" scale_is_2
  "$NOCTALIA" msg config-set dock.enabled false > /dev/null || true
  "$NOCTALIA" msg theme-mode-set light > /dev/null

  HOME="$H" XDG_CONFIG_HOME="$H/.config" LC_ALL=C.UTF-8 ANDROMEDA_LOG_LEVEL=debug "$TIME" > "$OUT/time.log" 2>&1 &
  app=$!
  wait_for "Time drew no first frame" grep -q "first frame" "$OUT/time.log"
  wait_for "Time did not follow the light scheme" grep -q "scheme light" "$OUT/time.log"
  wait_for "the timers did not arrive" grep -q "0 timers" "$OUT/time.log"
  wtype -s 200 -M ctrl -k 5 -m ctrl
  shot empty-light

  "$NOCTALIA" msg timer-start 6m Tea > /dev/null
  "$NOCTALIA" msg timer-start 45m Bread > /dev/null
  wait_for "the timers of another program did not show" grep -q "2 timers" "$OUT/time.log"
  shot two-light
  # What the page says is the time of a timer that runs: 5:5x of six minutes.
  tesseract "$OUT/two-light.png" - --psm 11 2> /dev/null > "$OUT/two.txt" || true
  grep -Eq "5:[0-9]{2}" "$OUT/two.txt" || fail "the page does not count the first timer"

  read -r wx wy < <("$ANDROMEDA" windows --json | jq -r ".[] | select(.app_id == \"dev.andromeda.Time\") | \"\(.x) \(.y)\"")
  # The Nth button of the page: pause, a minute more and stop of the first timer, then the lengths.
  press() {
    local at
    read -ra at < <(grep -o "timer buttons at .*" "$OUT/time.log" | tail -1 | tr -c "0-9\n" " ")
    "$POINTER" 1440 900 move $((wx + at[2 * $1])) $((wy + at[2 * $1 + 1])) pause 300 click 272 pause 200 > /dev/null
  }
  first_is() { "$NOCTALIA" msg timer-status | jq -e ".[] | select(.name == \"Tea\") | $1" > /dev/null; }
  press 0
  wait_for "Pause did not pause it" first_is ".state == \"paused\""
  shot paused-light
  # Paused, it comes after the one that runs: the first is Bread now.
  "$NOCTALIA" msg timer-stop "$("$NOCTALIA" msg timer-status | jq -r ".[] | select(.name == \"Bread\") | .id")" > /dev/null
  wait_for "a timer stopped by another program stayed" grep -q "1 timers" "$OUT/time.log"
  sleep 0.5
  press 0
  wait_for "Resume did not resume it" first_is ".state == \"running\""
  press 1
  wait_for "no minute was added" first_is ".left > 390"
  press 2
  wait_for "Stop did not stop it" timers_are ""
  empty_again() { tail -n +2 "$OUT/time.log" | grep -o "[0-9]* timers" | tail -1 | grep -qx "0 timers"; }
  wait_for "the page kept the stopped timer" empty_again
  sleep 0.5
  press 1 # with no timer the lengths come first: 10 min
  wait_for "a press on 10 min started none" timers_are ":running"

  "$NOCTALIA" msg theme-mode-set dark > /dev/null
  wait_for "Time did not follow the dark scheme" grep -q "scheme dark" "$OUT/time.log"
  shot two-dark
  kill "$app"
'
echo "PASS; artifacts: $OUT"
