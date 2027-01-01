#!/usr/bin/env bash
# wp_single_pixel_buffer_manager_v1 is offered, and a window whose content is one red single-pixel buffer scaled by
# wp_viewporter shows solid red across its box.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly CLIENT="${ANDROMEDA_SURFACE_PROTOCOLS_CLIENT:-./build-debug/tests/surface-protocols-client}"
readonly LOG="$ANDROMEDA_RUNTIME_DIR/single-pixel.log"
readonly SHOT="$ANDROMEDA_RUNTIME_DIR/single-pixel.png"

cat >> "$ANDROMEDA_CONFIG" <<'CONF'

[animation]
enabled = false

[colors]
backdrop = "#000000FF"

[appearance]
border_width = 0
corner_radius = 0

[appearance.shadow]
enabled = false
CONF
"$ANDROMEDA" msg config-reload > /dev/null

"$CLIENT" single-pixel > "$LOG" 2>&1 &
await_events "$LOG" mapped 1 "the single-pixel window"
"$ANDROMEDA" settle
read -r x y w h < <("$ANDROMEDA" windows --json | jq -r '.[] | select(.title == "single-pixel") | "\(.x) \(.y) \(.w) \(.h)"')
grim "$SHOT"
region="$((w - 8))x$((h - 8))+$((x + 4))+$((y + 4))"
red=$("$ANDROMEDA_PIXEL_PROBE" "$SHOT" count 'r > 0.95 && g < 0.05 && b < 0.05' "$region")
total=$(((w - 8) * (h - 8)))
if ((red != total)); then
  echo "the single-pixel window is not solid red: $red of $total pixels in $region"
  exit 1
fi
echo "single-pixel buffer filled ${w}x$h with red"

# The window's corner radius rounds the colour too: the backdrop shows outside the arc, the colour inside it.
sed -i 's/^corner_radius = 0$/corner_radius = 48/' "$ANDROMEDA_CONFIG"
"$ANDROMEDA" msg config-reload > /dev/null
"$ANDROMEDA" settle
grim "$SHOT"
for corner in "$x $y" "$((x + w - 6)) $y" "$x $((y + h - 6))" "$((x + w - 6)) $((y + h - 6))"; do
  read -r cx cy <<< "$corner"
  red=$("$ANDROMEDA_PIXEL_PROBE" "$SHOT" count 'r > 0.05' "6x6+$cx+$cy")
  if ((red != 0)); then
    echo "the single-pixel window is not rounded at $cx,$cy: $red of 36 pixels are red"
    exit 1
  fi
done
red=$("$ANDROMEDA_PIXEL_PROBE" "$SHOT" count 'r > 0.95 && g < 0.05 && b < 0.05' "$((w - 96))x$((h - 8))+$((x + 48))+$((y + 4))")
if ((red != (w - 96) * (h - 8))); then
  echo "the rounded single-pixel window lost colour between its corners: $red of $(((w - 96) * (h - 8))) pixels"
  exit 1
fi
echo "single-pixel buffer follows the window's corner radius"
