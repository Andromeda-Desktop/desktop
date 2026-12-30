#!/usr/bin/env bash
# The glass of a clock is clear, so its face alone need not stand out by 3:1: on every edge the face, or the bright rim
# with the dark line round it, does, over any even backdrop (rulebook 05). set_glass_mask_frost (v39) turns clear glass
# into frosted glass and back.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly LAYER_LOG="$ANDROMEDA_RUNTIME_DIR/glass-clock-edge-layer.log"
readonly SHOT="$ANDROMEDA_RUNTIME_DIR/edge.png"

cat >> "$ANDROMEDA_CONFIG" <<'CONFIG'

[animation]
enabled = false
[appearance.blur]
enabled = true
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null

mkfifo "$ANDROMEDA_RUNTIME_DIR/layer.fifo"
env LAYER_CONTROL=1 LAYER_DSK_VERSION=39 "$ANDROMEDA_LAYER_CLIENT" HEADLESS-1 200 \
  < "$ANDROMEDA_RUNTIME_DIR/layer.fifo" > "$LAYER_LOG" 2>&1 &
exec {layer_fd}> "$ANDROMEDA_RUNTIME_DIR/layer.fifo"
await_lines "$LAYER_LOG" ready 1

layer_command() {
  local action=$1 label=$2
  shift 2
  printf '%s %s %s\n' "$action" "$label" "$*" >&"$layer_fd"
  await_lines "$LAYER_LOG" "done $label" 1
}
red() {
  local value _
  read -r value _ < <("$ANDROMEDA_PIXEL_PROBE" "$SHOT" pixel "$1" "$2")
  echo "$value"
}
# The largest contrast between two of the grey levels given.
contrast() {
  awk 'function lin(v) { v /= 255; return v <= 0.04045 ? v / 12.92 : ((v + 0.055) / 1.055) ^ 2.4 }
    { v = lin($1) + 0.05; if (NR == 1 || v < lo) lo = v; if (NR == 1 || v > hi) hi = v }
    END { printf "%.2f\n", hi / lo }'
}
at_least() { awk -v v="$1" -v lo="$2" 'BEGIN { exit !(v >= lo) }'; }

# The mask covers 104..296 x 44..156: the middle of its left edge, the middle of its top edge, and its face.
for grey in 00 1a 33 4d 66 80 99 b3 cc e6 ff; do
  layer_command dsk-glass-mask "off-$grey" 0 0 0 0
  layer_command color "fill-$grey" "ff$grey$grey$grey"
  layer_command dsk-glass-mask "on-$grey" 100 40 200 120
  # The glass picks its tone with the first measure of the backdrop, and the last one's may still show until then.
  sleep 0.9 # real time: the backdrop is measured on a timer
  "$ANDROMEDA" settle > /dev/null
  grim -o HEADLESS-1 "$SHOT"
  back=$(red 40 100)
  face=$({ echo "$back"; red 200 100; } | contrast)
  left=$(for x in {98..112}; do red "$x" 100; done | contrast)
  top=$(for y in {38..52}; do red 200 "$y"; done | contrast)
  low=$(for x in {98..112}; do red "$x" 142; done | contrast)
  bottom=$(for y in {148..162}; do red 200 "$y"; done | contrast)
  foot=$({ echo "$back"; red 200 142; } | contrast)
  echo "over $grey: face $face, at the foot $foot, left edge $left, at the foot $low, top edge $top, bottom edge $bottom"
  at_least "$face" 2.1 || { echo "the face stands out only $face:1 over $grey"; exit 1; }
  for edge in "$left" "$top" "$low" "$bottom"; do
    at_least "$face" 3 || at_least "$edge" 3 || { echo "an edge stands out only $edge:1 over $grey"; exit 1; }
  done
done

face_at() {
  "$ANDROMEDA" settle > /dev/null
  grim -o HEADLESS-1 "$SHOT"
  red 200 100
}
layer_command dsk-glass-mask off 0 0 0 0
layer_command color dark ff333333
layer_command dsk-glass-mask on 100 40 200 120
sleep 0.9 # real time: the backdrop is measured on a timer
clear=$(face_at)
layer_command dsk-glass-frost half 50
half=$(face_at)
layer_command dsk-glass-frost whole 100
frosted=$(face_at)
layer_command dsk-glass-frost none 0
again=$(face_at)
echo "over 33: clear $clear, half $half, frosted $frosted"
(( clear + 20 < half && half + 20 < frosted )) || { echo "frost does not go from clear to frosted"; exit 1; }
(( again == clear )) || { echo "clear again draws $again, not $clear"; exit 1; }
