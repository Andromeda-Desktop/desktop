#!/usr/bin/env bash
# A window whose client draws into a turned buffer shows the same part of its content while a resize crops it as at rest.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

cat >> "$ANDROMEDA_CONFIG" <<'CONFIG'
[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0
[layout.scrolling]
default_extent_fraction = 1.0
[animation]
duration_ms = 1000
curve = "linear"
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null
"$ANDROMEDA" clock-freeze > /dev/null
readonly SHOT="$ANDROMEDA_RUNTIME_DIR/crop.png"
TURNED_HALVES=1 FOLLOW_CONFIGURES=1 RESIZE_ON_STDIN=1 "$ANDROMEDA_UNMAP_CLIENT" turned 1264 704 \
  < <(sleep 60) > "$ANDROMEDA_RUNTIME_DIR/turned.log" 2>&1 &
await_events "$ANDROMEDA_RUNTIME_DIR/turned.log" mapped 1
"$ANDROMEDA" clock-advance 2000 > /dev/null
halves() { grim "$SHOT"; "$ANDROMEDA_PIXEL_PROBE" "$SHOT" count 'b > 0.9 && r < 0.1' 'r > 0.9 && b < 0.1'; }
read -r blue red <<< "$(halves)"
((blue > 300000 && red > 300000)) || { echo "setup: at rest blue $blue red $red"; exit 1; }
"$ANDROMEDA" msg window-modify-width-right:-0.4 > /dev/null
"$ANDROMEDA" clock-advance 900 > /dev/null
read -r cropped_blue cropped_red <<< "$(halves)"
if ((cropped_blue < blue * 95 / 100 || cropped_red > red / 2)); then
  echo "the crop shows the wrong side: blue $blue -> $cropped_blue, red $red -> $cropped_red"
  exit 1
fi
