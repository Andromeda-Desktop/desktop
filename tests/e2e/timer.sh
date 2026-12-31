#!/usr/bin/env bash
# Timers end to end: "timer 3s tea" typed into search counts, ends with a notification that stays over a fullscreen
# window until it is answered, and the timers are still there after the shell was killed: one that ended meanwhile shows
# at once. Shots (typed, list, calendar, done, fullscreen, late) and noctalia.log go to $OUT (default ./artifacts/timer).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/timer}
source "$(dirname "$0")/lib.sh"
boot_headless 1
printf '\n[accessibility]\nui_scale = 1.0\n' >> "$RUNTIME/home/.config/andromeda/shell/config.toml"

export ANDROMEDA_LOG_LEVEL=debug
with_noctalia '
  WAIT_S=10
  fail() { echo "FAIL: $*" >&2; exit 1; }
  msg() { "$NOCTALIA" msg "$@"; }
  state() { msg timer-status | jq -r "map(.name + \":\" + .state) | join(\",\")"; }
  is() { [[ $(state) == "$1" ]]; }
  id() { msg timer-status | jq -r ".[] | select(.name == \"$1\") | .id"; }
  wtype -s 3600000 &

  # Typed into search: the row says what Enter does.
  open_launcher "timer 3s tea"; grim "$OUT/typed.png"
  wtype -k Return
  wait_for "\"timer 3s tea\" did not start: $(state)" is "tea:running"
  wait_for "it did not end" is "tea:done"
  settle_shell; sleep 1; grim "$OUT/done.png"
  # It stays: a normal banner would be gone by now.
  sleep 6
  is "tea:done" || fail "it went away unanswered"
  grim "$OUT/still.png"
  msg notification-action-latest more > /dev/null
  wait_for "+1 min did not start it again" is "tea:running"

  # The list, a pause and an end by id.
  msg timer-start 25 focus > /dev/null
  msg timer-pause "$(id focus)" > /dev/null
  is "tea:running,focus:paused" || fail "pause: $(state)"
  open_launcher "timer"; grim "$OUT/list.png"
  "$NOCTALIA" msg panel-close > /dev/null
  # The clock opens them too.
  msg panel-open calendar > /dev/null
  wait_for "the calendar did not open" eval "[[ \$(msg panel-state) == calendar && \$(msg panel-rect) != none ]]"
  settle_shell; sleep 1; grim "$OUT/calendar.png"
  msg panel-close > /dev/null
  msg timer-stop "$(id tea)" > /dev/null
  is "focus:paused" || fail "stop: $(state)"
  if msg timer-stop 999 | grep -q ok; then fail "stopped a timer that is not there"; fi

  # Over a fullscreen window.
  foot --fullscreen --title=film sh -c "sleep 600" > /dev/null 2>&1 &
  wait_for "the window did not open" eval "\"$ANDROMEDA\" windows --json | jq -e \"any(.[]; .title == \\\"film\\\")\" > /dev/null"
  settle_shell
  msg timer-start 1s film > /dev/null
  wait_for "it did not end over the window" is "film:done,focus:paused"
  settle_shell; sleep 1; grim "$OUT/fullscreen.png"
  msg timer-stop "$(id film)" > /dev/null

  # Killed: what counted goes on, what ended meanwhile shows. The shell saves in the background, so a kill in the same
  # moment could come before the last timer is on the disk.
  msg timer-start 3s oven > /dev/null
  msg timer-start 5 bread > /dev/null
  wait_for "the timers were not saved" grep -q bread "$HOME/.local/state/andromeda/shell/state.toml"
  kill -KILL %1; wait %1 2> /dev/null || true
  sleep 4
  "$NOCTALIA" > "$OUT/noctalia-again.log" 2>&1 &
  wait_for "the timers were not back" is "oven:done,bread:running,focus:paused"
  # Negated: tesseract misreads light text on dark glass. It may join two words.
  pop_up_says() {
    grim -g "912,40 368x140" "$OUT/pop-up.png"
    magick "$OUT/pop-up.png" -colorspace Gray -negate -resize 300% png:- | tesseract - - --psm 11 2> /dev/null | grep -qi "$1"
  }
  wait_for "the pop-up of the one that ended did not come back" pop_up_says "oven *is *done"
  grim "$OUT/late.png"
  left=$(msg timer-status | jq ".[] | select(.name == \"bread\") | .left")
  ((left < 297 && left > 240)) || fail "bread has $left s left"
'
echo "PASS; artifacts: $OUT"
