#!/usr/bin/env bash
# What a client declares opaque is drawn opaque, also where its own pixels are not: Chrome's toolbar and page miss each
# other by part of a pixel at a fractional scale, and the wallpaper showed through as a dashed line. The transparent
# margin around the window stays transparent, with no dark edge, and a client that declares nothing stays see-through.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"
readonly SHOT="$ANDROMEDA_RUNTIME_DIR/declared-opaque.png"
readonly WALLPAPER='r > 0.8 && b > 0.8 && g < 0.2'
readonly BLACK='r < 0.15 && b < 0.15 && g < 0.2'

cat >> "$ANDROMEDA_CONFIG" <<'CONFIG'
[animation]
enabled = false
[appearance]
window_edge = false
border_width = 0
outer_border_width = 0
corner_radius = 0
[appearance.shadow]
enabled = false
[[window_rule]]
match.title = "^(declared|see-through)$"
default_floating = true
default_floating_size_px = { width = 401, height = 301 }
default_position = { x = 101, y = 51, anchor = "top_left" }
[output."HEADLESS-1"]
scale = 1.5
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null
magick -size 860x480 xc:'#ff00ff' -depth 8 "bgra:$ANDROMEDA_RUNTIME_DIR/wallpaper.bgra"
LAYER_IMAGE="$ANDROMEDA_RUNTIME_DIR/wallpaper.bgra" "$ANDROMEDA_LAYER_CLIENT" HEADLESS-1 0 \
  > "$ANDROMEDA_RUNTIME_DIR/wallpaper.log" 2>&1 &

# Shows the client alone and photographs it; the window covers 602x452 px from 151,76.
shoot() {
  local title=$1
  shift
  env TRANSPARENT_ROW=1 "$@" "$ANDROMEDA_FRACTIONAL_CLIENT" "$title" 401 301 1 > "$ANDROMEDA_RUNTIME_DIR/$title.log" 2>&1 &
  await_window "$title"
  await_lines "$ANDROMEDA_RUNTIME_DIR/$title.log" 'mapped 401x301 .* scale 180/120' 1
  "$ANDROMEDA" settle
  grim "$SHOT"
}
inside() { "$ANDROMEDA_PIXEL_PROBE" "$SHOT" count "$1" 590x440+157+82; }

shoot see-through
control=$(inside "$WALLPAPER")
((control >= 590)) || { echo "setup: the transparent row shows only $control wallpaper pixels"; exit 1; }
kill "$!"
await_window_closed see-through

shoot declared DECLARE_OPAQUE=1
shown=$(inside "$WALLPAPER")
((shown == 0)) || { echo "$shown wallpaper pixels show through a window that declares itself opaque"; exit 1; }
dark=$("$ANDROMEDA_PIXEL_PROBE" "$SHOT" count "$BLACK" 620x470+142+67)
row=$(inside "$BLACK")
((row >= 590 && dark <= 610)) || { echo "the undrawn row is $row px dark and the window with its margin $dark px"; exit 1; }
echo "a declared opaque window shows no wallpaper ($control px without the declaration)"
