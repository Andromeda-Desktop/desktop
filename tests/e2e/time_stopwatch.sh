#!/usr/bin/env bash
# The stopwatch on the Timers page of the Time app, at scale 2: it starts, marks laps, pauses, goes on and resets, by its
# buttons and by the keyboard, and it counts on while the app is closed. Shots and logs go to $OUT.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/time-stopwatch}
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
  LOG=$OUT/time.log
  fail() { echo "FAIL: $*" >&2; grep stopwatch "$LOG" >&2 || true; exit 1; }
  shot() { sleep 0.7; settle_shell; grim "$OUT/$1.png"; }
  said() { grep -o "stopwatch [rs].*" "$LOG" | tail -1 | grep -Eq "$1"; }
  "$ANDROMEDA" msg config-reload > /dev/null
  scale_is_2() { "$ANDROMEDA" outputs --json | jq -e ".[0].scale == 2" > /dev/null; }
  wait_for "the output did not take scale 2" scale_is_2
  "$NOCTALIA" msg config-set dock.enabled false > /dev/null || true
  "$NOCTALIA" msg theme-mode-set light > /dev/null

  open() {
    LOG=$OUT/$1.log
    HOME="$H" XDG_CONFIG_HOME="$H/.config" XDG_STATE_HOME="$H/.state" LC_ALL=C.UTF-8 ANDROMEDA_LOG_LEVEL=debug "$TIME" > "$LOG" 2>&1 &
    app=$!
    wait_for "Time drew no first frame" grep -q "first frame" "$LOG"
    wait_for "Time did not follow the scheme" grep -q "scheme $2" "$LOG"
    wait_for "the timers did not arrive" grep -q "0 timers" "$LOG"
    wtype -s 200 -M ctrl -k 5 -m ctrl
    wait_for "the Timers page did not show" grep -q "timer buttons at" "$LOG"
    read -r wx wy < <("$ANDROMEDA" windows --json | jq -r ".[] | select(.app_id == \"dev.andromeda.Time\") | \"\(.x) \(.y)\"")
    sleep 0.5
  }
  # The Nth button of the page; -1 is the one that shows the timers or the stopwatch.
  press() {
    local at n=$1
    read -ra at < <(grep -o "timer buttons at .*" "$LOG" | tail -1 | tr -c "0-9\n" " ")
    ((n >= 0)) || n=$((${#at[@]} / 2 - 1))
    "$POINTER" 1440 900 move $((wx + at[2 * n])) $((wy + at[2 * n + 1])) pause 300 click 272 pause 200 > /dev/null
  }

  open first light
  press -1
  shot new-light
  press 0
  wait_for "Start did not start it" said "runs at 0:0[0-9].*, 0 laps"
  press 1
  wait_for "Lap marked none" said "runs .* 1 laps"
  sleep 1
  wtype -s 200 -k l
  wait_for "L marked no lap" said "runs .* 2 laps"
  wtype -s 200 -k l
  wait_for "L marked no third lap" said "runs .* 3 laps"
  shot laps-light

  # Closed and opened again it went on, on the page that showed.
  sleep 1 # the state is on disk
  kill "$app"; wait "$app" || true
  sleep 4
  open second light
  shot again-light
  press 0
  wait_for "Pause did not pause it" said "stands .* 3 laps"
  # Seconds over the whole run: more than the two waits, so it counted while the app was closed.
  read -r seconds < <(grep -o "stands at [0-9:]*" "$LOG" | tail -1 | sed "s/.*:0*\([0-9]\)/\1/")
  ((seconds >= 8)) || fail "it stood still while the app was closed: $seconds s"
  shot paused-light
  # Held for a second and a half, it is one press: with repeats it would stand and run in turn.
  before=$(grep -c "stopwatch [rs]" "$LOG")
  wtype -s 200 -P space -s 1500 -p space
  wait_for "Space did not resume it" said "runs .* 3 laps"
  (($(grep -c "stopwatch [rs]" "$LOG") == before + 1)) || fail "a held Space pressed more than once"
  "$NOCTALIA" msg theme-mode-set dark > /dev/null
  wait_for "Time did not follow the dark scheme" grep -q "scheme dark" "$LOG"
  shot laps-dark
  press 0
  wait_for "Pause did not pause it again" said "stands .* 3 laps"
  sleep 0.5
  press 1
  wait_for "Reset left something" said "stands at 0:00.0, 0 laps"

  # The other half is the timers page as it was.
  sleep 0.5
  press -1
  shot timers-dark
  sleep 0.5
  press 1
  timer_runs() { "$NOCTALIA" msg timer-status | jq -e "length == 1 and .[0].state == \"running\"" > /dev/null; }
  wait_for "a press on 10 min started none" timer_runs
  kill "$app"
'
echo "PASS; artifacts: $OUT"
