#!/usr/bin/env bash
# harness: outputs=1
# An oversized first buffer must not make the animated or settled frame run
# into the edges of a floating workspace. A per-window border may be wider
# than the workspace's default border allowance.
set -euo pipefail
source "$(dirname "$ANDROMEDA_HARNESS_LIB")/title_bar.sh"
cat >> "$ANDROMEDA_CONFIG" <<'CONFIG'
[layout]
mode = "floating"
gap = 8
[animation]
duration_ms = 3000
curve = "linear"
[animation.windows_in]
style = "popin"
scale = 0.5
[colors]
backdrop = "#000000FF"
[colors.border]
focused = "#FF0000"
unfocused = "#FF0000"
[appearance]
ui_scale = 1.0
border_width = 0
outer_border_width = 0
corner_radius = 0
window_edge = false
[appearance.shadow]
enabled = false
[appearance.title_bar]
mode = "forced"
height = 28
[[window_rule]]
match.title = "^oversized-float$"
border_width = 12
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null
"$ANDROMEDA" clock-freeze > /dev/null
"$ANDROMEDA_FRACTIONAL_CLIENT" oversized-float 1600 900 > "$ANDROMEDA_RUNTIME_DIR/oversized-float.log" 2>&1 &
title_bar_wait_field oversized-float floating true
title_bar_wait_field oversized-float title_bar true

assert_content_inside() {
  local image="$ANDROMEDA_RUNTIME_DIR/oversized-float-$1.png"
  local x y w h
  grim -o HEADLESS-1 "$image"
  read -r x y w h < <("$ANDROMEDA_PIXEL_PROBE" "$image" bbox 'g > 0.1 || b > 0.1')
  if ((w < 900 || h < 550 || x + w > 1260 || y + h > 700)); then
    echo "$1: content box ${w}x${h}+${x}+${y} does not fit the gap and 12 px border"
    return 1
  fi
}

"$ANDROMEDA" clock-advance 2700 > /dev/null
assert_content_inside animating
"$ANDROMEDA" clock-advance 400 > /dev/null
"$ANDROMEDA" settle > /dev/null
assert_content_inside settled
title_bar_wait_box oversized-float 1159x652+60+48
"$ANDROMEDA" clock-resume > /dev/null
echo "the complete float respected the output gap during and after its opening animation"
