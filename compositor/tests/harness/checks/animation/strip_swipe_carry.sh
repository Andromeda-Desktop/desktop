#!/usr/bin/env bash
# A swipe along the scrolling strip hands its speed to the settle, and a second swipe takes the strip where it is on
# screen, on the frozen clock: the frame after the release moves about as far as the fingers' last one, and the frame
# in which the second swipe takes hold does not move the strip.
set -euo pipefail

source "$ANDROMEDA_HARNESS_LIB"

readonly IMAGE="$ANDROMEDA_RUNTIME_DIR/strip-swipe-carry.png"
readonly BAND=1280x8+0+356

cat >> "$ANDROMEDA_CONFIG" <<'EOF'

[colors]
backdrop = "#000000FF"

[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0

[appearance.shadow]
enabled = false

[layout.scrolling]
default_extent_fraction = 1.0
EOF
"$ANDROMEDA" msg config-reload > /dev/null

count=0
for color in ff0000 0000ff 00ff00; do
  foot --title="$color" -o "colors-dark.background=$color" -o colors-dark.alpha=1.0 sh -c 'sleep 120' > /dev/null 2>&1 &
  count=$((count + 1))
  await_count "$count"
done
"$ANDROMEDA" msg window-focus-left > /dev/null
"$ANDROMEDA" msg window-focus-left > /dev/null
"$ANDROMEDA" settle > /dev/null

swipe() { "$ANDROMEDA" swipe-test "$@" > /dev/null; }
frame() { "$ANDROMEDA" clock-advance 16 > /dev/null; }
# The right edge of the red window, the first column.
edge() {
  local x w
  grim "$IMAGE"
  read -r x _ w _ < <("$ANDROMEDA_PIXEL_PROBE" "$IMAGE" bbox 'r > 0.8 && g < 0.1 && b < 0.1' "$BAND")
  echo $((x + w))
}

"$ANDROMEDA" clock-freeze > /dev/null
t=1000
swipe begin "$t"
swipe update "$((t += 16))" -20 0
for _ in $(seq 34); do
  swipe update "$((t += 16))" -25 0
  frame
done
before=$(edge)
swipe update "$((t += 16))" -25 0
frame
last=$(edge)
finger=$((before - last))
swipe end "$t" 0
frame
first=$(edge)
carried=$((last - first))
if ((finger < 20 || carried * 100 < finger * 85 || carried > finger * 3)); then
  echo "the release did not carry the fingers' speed: $finger px in their last frame, $carried px in the next"
  exit 1
fi

frame
held=$(edge)
((held > 20)) || { echo "the strip landed too early to be caught: $held"; exit 1; }
t=$((t + 200))
swipe begin "$t"
swipe update "$((t += 8))" -20 0
frame
caught=$(edge)
if ((caught < held - 2 || caught > held + 2)); then
  echo "the second swipe moved the strip as it took hold: $held -> $caught"
  exit 1
fi
swipe update "$((t += 8))" -10 0
frame
moved=$(edge)
if ((moved >= caught || moved < caught - 20)); then
  echo "the second swipe does not track the fingers: $caught -> $moved"
  exit 1
fi
swipe end "$((t + 200))" 0
"$ANDROMEDA" clock-advance 2000 > /dev/null
"$ANDROMEDA" settle > /dev/null
