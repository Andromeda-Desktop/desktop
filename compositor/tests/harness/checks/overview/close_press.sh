#!/usr/bin/env bash
# A press while the overview zooms back in waits for the close to land, then reaches the window under the pointer: the
# windows stay hidden behind their cards until teardown. A click made during the close arrives as press and release; a
# press still held when the close lands is released into the same window.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly BTN_LEFT=272 W=1280 H=720
readonly LOG="$ANDROMEDA_RUNTIME_DIR/close-press.log"

cat >> "$ANDROMEDA_CONFIG" <<'EOF'

[animation.overview]
duration_ms = 1000
curve = "linear"
EOF
"$ANDROMEDA" msg config-reload > /dev/null

"$ANDROMEDA_SEAT_LOG_CLIENT" close-press > "$LOG" 2>&1 &
await_window close-press
"$ANDROMEDA" settle
window=$(window_by_title close-press)
x=$(jq -r '(.x + .w / 2 | round)' <<< "$window")
y=$(jq -r '(.y + .h / 2 | round)' <<< "$window")
# The client binds wl_pointer once the virtual pointer makes the seat advertise it.
"$ANDROMEDA_POINTER_CLIENT" "$W" "$H" move "$x" "$y" pause 300 > /dev/null
await_events "$LOG" pointer-enter 1

pressed="pointer-button code=$BTN_LEFT state=pressed"
released="pointer-button code=$BTN_LEFT state=released"

"$ANDROMEDA" msg overview-open > /dev/null
"$ANDROMEDA" settle
"$ANDROMEDA" clock-freeze
"$ANDROMEDA" msg overview-close > /dev/null
"$ANDROMEDA" clock-advance 300
"$ANDROMEDA_POINTER_CLIENT" "$W" "$H" move "$x" "$y" click "$BTN_LEFT" > /dev/null
"$ANDROMEDA" clock-advance 800
"$ANDROMEDA" clock-resume
await_events "$LOG" "$released" 1 "a click made during the close"
if (($(events "$LOG" "$pressed") != 1)); then
  echo "a click made during the close did not arrive as one press: $(tr '\n' '|' < "$LOG")"
  exit 1
fi

"$ANDROMEDA" msg overview-open > /dev/null
"$ANDROMEDA" settle
"$ANDROMEDA" clock-freeze
"$ANDROMEDA" msg overview-close > /dev/null
"$ANDROMEDA" clock-advance 300
pointer_hold "$W" "$H" move "$x" "$y" press "$BTN_LEFT" -- release "$BTN_LEFT"
"$ANDROMEDA" clock-advance 800
"$ANDROMEDA" clock-resume
await_events "$LOG" "$pressed" 2 "a press held across the close"
if (($(events "$LOG" "$released") != 1)); then
  echo "a press still held when the close landed was released early: $(tr '\n' '|' < "$LOG")"
  pointer_release
  exit 1
fi
pointer_release
await_events "$LOG" "$released" 2 "the release of a press held across the close"
sequence=$(grep -E '^pointer-(enter|leave|button)' "$LOG" | tail -n 3 | tr '\n' '|')
if [[ $sequence != *"state=pressed|$released|" ]]; then
  echo "the held press did not release into the window it pressed: $sequence"
  exit 1
fi
echo "a press during the overview close reaches the window under the pointer once the close lands"
