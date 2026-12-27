#!/usr/bin/env bash
# With the shipped spring settings, a tile that shrinks for a new neighbour gets its final size as the motion starts, so
# its client lays out once and early. Its last full-size frame covers the box for the whole slide, so no frame shows a
# hole or a stretched edge; the redrawn one takes over as the slide rests. Frame by frame on the frozen clock, the
# survivor is red until it redraws at a new size in green.
set -euo pipefail

source "$ANDROMEDA_HARNESS_LIB"

readonly IMAGE="$ANDROMEDA_RUNTIME_DIR/tiled-final-size-first.png"
readonly BAND=1280x8+0+356
readonly SURVIVOR_LOG="$ANDROMEDA_RUNTIME_DIR/final-first-survivor.log"

cat >> "$ANDROMEDA_CONFIG" <<'EOF'

[colors]
backdrop = "#000000FF"

[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0

[appearance.shadow]
enabled = false

[layout]
mode = "master"
EOF
"$ANDROMEDA" msg config-reload > /dev/null

spawn() {
  local title=$1
  "$ANDROMEDA_UNMAP_CLIENT" "$title" 1200 700 > "$ANDROMEDA_RUNTIME_DIR/$title.log" 2>&1 &
  for _ in $(seq 80); do
    window=$("$ANDROMEDA" windows --json | jq -c --arg title "$title" '.[] | select(.title == $title)')
    [[ -n $window ]] && return 0
    sleep 0.025
  done
  echo "timed out waiting for $title"
  return 1
}

# "survivor_right green" on a band across the middle: the survivor's right edge (exclusive) in either colour, and
# whether it shows its redrawn green buffer.
sample() {
  grim "$IMAGE"
  local x w green
  read -r x _ w _ < <("$ANDROMEDA_PIXEL_PROBE" "$IMAGE" bbox 'b < 0.1 && (r > 0.8 || g > 0.8)' "$BAND")
  green=$("$ANDROMEDA_PIXEL_PROBE" "$IMAGE" count 'r < 0.1 && g > 0.8 && b < 0.1' "$BAND")
  echo "$((x + w)) $((green > 0 ? 1 : 0))"
}

"$ANDROMEDA" clock-freeze > /dev/null
LOG_CONFIGURES=1 FILL_COLOR=0xFFFF0000 RESIZE_FILL_COLOR=0xFF00FF00 spawn final-first-survivor
"$ANDROMEDA" clock-advance 2000 > /dev/null
"$ANDROMEDA" settle > /dev/null
read -r before green < <(sample)
if ((green)); then
  echo "the survivor redrew before its neighbour opened"
  exit 1
fi

first_size=$(grep configured-size "$SURVIVOR_LOG" | tail -n 1)
FILL_COLOR=0xFF0000FF spawn final-first-opener
edges=()
greens=()
for frame in $(seq 32); do
  ((frame == 5)) && early_size=$(grep configured-size "$SURVIVOR_LOG" | tail -n 1)
  sleep 0.03 # real time: lets the client answer the frame's configure before the next clock step
  "$ANDROMEDA" clock-advance 16 > /dev/null
  read -r edge green < <(sample)
  edges+=("$edge")
  greens+=("$green")
done
"$ANDROMEDA" clock-advance 2000 > /dev/null
"$ANDROMEDA" settle > /dev/null
read -r final green < <(sample)
if ((before - final < 300 || !green)); then
  echo "the survivor did not shrink and redraw for its neighbour: $before -> $final, green $green"
  exit 1
fi

last_size=$(grep configured-size "$SURVIVOR_LOG" | tail -n 1)
if [[ $early_size == "$first_size" || $early_size != "$last_size" ]]; then
  echo "the survivor got its final size late: $early_size 4 frames into the slide, $last_size at rest"
  exit 1
fi
if ((edges[4] - final < 100)); then
  echo "the survivor did not slide: edge ${edges[4]} at frame 4, final $final: ${edges[*]}"
  exit 1
fi
for i in "${!edges[@]}"; do
  if ((greens[i] && edges[i] - final > 2)); then
    echo "the redrawn frame showed before the slide rested: frame $i, edge ${edges[i]}, final $final: ${edges[*]}"
    exit 1
  fi
done
echo "the shrinking tile redrew early and its last frame covered it from ${edges[0]} to $final"
