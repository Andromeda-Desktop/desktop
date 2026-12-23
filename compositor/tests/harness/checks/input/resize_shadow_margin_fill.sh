#!/usr/bin/env bash
# A tile dragged wider than its client has drawn is covered by the client's edge pixels, also when the client draws a
# transparent shadow margin around its window: the margin never shows as a hole between the content and the tile edge.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly IMAGE="$ANDROMEDA_RUNTIME_DIR/margin-fill.png"
readonly DX=120
cat >> "$ANDROMEDA_CONFIG" <<'CONFIG'

[colors]
backdrop = "#FF0000FF"

[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0
window_edge = false

[appearance.shadow]
enabled = false

[layout.scrolling]
default_extent_fraction = 0.5
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null

HOLD_SIZE=1 "$ANDROMEDA_FRACTIONAL_CLIENT" margin-fill 628 704 10 > "$ANDROMEDA_RUNTIME_DIR/margin-fill.log" 2>&1 &
await_count 1
"$ANDROMEDA" settle > /dev/null
read -r x y w h < <(window_by_title margin-fill | jq -r '"\(.x) \(.y) \(.w) \(.h)"')

pointer_hold 1280 720 move $((x + w - 20)) $((y + h / 2)) mod logo press 273 \
  move $((x + w - 20 + DX)) $((y + h / 2)) -- release 273 mod none
"$ANDROMEDA" settle > /dev/null
grim "$IMAGE"
band="$((w + DX - 4))x40+$((x + 2))+$((y + 100))"
holes=$("$ANDROMEDA_PIXEL_PROBE" "$IMAGE" count 'r > 0.2' "$band")
pointer_release
if ((holes != 0)); then
  echo "$holes backdrop pixels show inside the dragged tile, band $band: $(window_by_title margin-fill | jq -c '[.x,.w]')"
  exit 1
fi
echo "the content covers the tile dragged $DX px wider than its client drew"
