#!/usr/bin/env bash
# harness: xcursor-theme=true
# input.cursor.shake_to_find: a shaken pointer is drawn four times as large at the pointer, and returns to its own size
# when the motion ends or a button goes down. Motion that is no shake, a shake with a button held and one with the
# setting off leave it alone.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly OUTPUT_W=1280
readonly OUTPUT_H=720
readonly LEFT_BUTTON=272
readonly POINTER="${ANDROMEDA_POINTER_CLIENT:-./build-debug/tests/pointer-client}"
readonly SHOT="$ANDROMEDA_RUNTIME_DIR/shake.png"

[[ -x $POINTER ]] || { echo "pointer client is not available"; exit 1; }

cat >> "$ANDROMEDA_CONFIG" <<'EOF'

[colors]
backdrop = "#0000FFFF"
EOF
"$ANDROMEDA" msg config-reload > /dev/null

magnification() { "$ANDROMEDA" cursor-state --json | jq -r '.ok.magnification // .magnification'; }
stop_shaking() {
  kill "$shaker" 2> /dev/null || true
  wait "$shaker" 2> /dev/null || true
}
is() { awk -v m="$(magnification)" -v want="$1" 'BEGIN {exit !(m > want - 0.01 && m < want + 0.01)}'; }
await_magnification() {
  for _ in $(seq 60); do
    is "$1" && return 0
    sleep 0.05
  done
  echo "$2: the pointer is drawn at $(magnification) times its size, expected $1"
  exit 1
}

# shake LEGS: pointer-client commands for runs of 300 px there and back, 100 ms each.
shake() {
  local leg at x
  for ((leg = 0; leg < $1; leg++)); do
    for at in 60 120 180 240 300; do
      x=$((leg % 2 == 0 ? 400 + at : 700 - at))
      printf 'move %d 360 pause 20 ' "$x"
    done
  done
}

"$POINTER" "$OUTPUT_W" "$OUTPUT_H" move 400 360
is 1 || { echo "the pointer starts at $(magnification) times its size"; exit 1; }

# One run across the screen and back is no shake.
# shellcheck disable=SC2046 # the words are arguments
"$POINTER" "$OUTPUT_W" "$OUTPUT_H" $(shake 2) mark done > /dev/null
is 1 || { echo "ordinary motion grew the pointer"; exit 1; }
"$POINTER" "$OUTPUT_W" "$OUTPUT_H" pause 700

# A long shake: large while it lasts, with the arrow's tip at the pointer.
# shellcheck disable=SC2046
"$POINTER" "$OUTPUT_W" "$OUTPUT_H" $(shake 30) > /dev/null &
shaker=$!
await_magnification 4 "while shaken"
# The theme's arrow is 3 px wide with its tip 1 px in, so the large one is 12 px wide.
grim "$SHOT"
box=$(magick "$SHOT" -fill black +opaque '#0000FF' -fill white -opaque '#0000FF' -negate -trim -format '%w %h' info:)
[[ $box == "12 12" ]] || { echo "the large arrow covers $box px, expected 12 12"; exit 1; }
stop_shaking
await_magnification 1 "after the shake"

# A press ends it at once: the pointer is needed as it is.
# shellcheck disable=SC2046
"$POINTER" "$OUTPUT_W" "$OUTPUT_H" $(shake 30) > /dev/null &
shaker=$!
await_magnification 4 "shaken again"
pointer_hold "$OUTPUT_W" "$OUTPUT_H" press "$LEFT_BUTTON" -- release "$LEFT_BUTTON"
is 1 || { echo "a press left the pointer at $(magnification) times its size"; exit 1; }
stop_shaking
pointer_release || { echo "pointer client failed: $(< "$POINTER_HOLD_LOG")"; exit 1; }
await_magnification 1 "after the press"

# With a button held the motion is work: nothing grows.
# shellcheck disable=SC2046
"$POINTER" "$OUTPUT_W" "$OUTPUT_H" press "$LEFT_BUTTON" $(shake 8) mark dragged release "$LEFT_BUTTON" > /dev/null
is 1 || { echo "a shake with a button held grew the pointer"; exit 1; }

# The harness wrote the table for its cursor theme; a second one is refused.
sed -i '/^\[input.cursor\]/a shake_to_find = false' "$ANDROMEDA_CONFIG"
"$ANDROMEDA" msg config-reload > /dev/null
# shellcheck disable=SC2046
"$POINTER" "$OUTPUT_W" "$OUTPUT_H" $(shake 8) mark off > /dev/null
is 1 || { echo "the pointer grew with shake_to_find = false"; exit 1; }

echo "a shaken pointer is drawn four times as large, and returns when the shake ends or a button goes down"
