#!/usr/bin/env bash
# The title bar's minimize button minimizes a floating window and is absent while the window tiles, and a window
# rule's title_bar_buttons replaces the configured buttons live.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

cat >> "$ANDROMEDA_CONFIG" <<'EOF'
[animation]
enabled = false
[appearance]
ui_scale = 1.0
border_width = 0
outer_border_width = 0
corner_radius = 0
[appearance.shadow]
enabled = false
[appearance.title_bar]
mode = "on"
height = 28
[colors.title_bar]
background = "#FF00FFFF"
background_unfocused = "#FF00FFFF"
close = "#00FF00FF"
maximize = "#FFFF00FF"
minimize = "#0000FFFF"
[[window_rule]]
match.title = "^ssd-buttons$"
default_floating = true
default_floating_size_px = { width = 480, height = 300 }
default_position = { x = 173, y = 109, anchor = "top_left" }
EOF
"$ANDROMEDA" msg config-reload > /dev/null

readonly TITLE=ssd-buttons
readonly IMAGE=$ANDROMEDA_RUNTIME_DIR/title-bar-buttons.png

window() { "$ANDROMEDA" windows --json | jq -c --arg title "$TITLE" '.[] | select(.title == $title)'; }


# The ink of the mark centred `offset` pixels left of the bar's right edge: blue, yellow, green, or bar.
slot() {
  local x y w ink
  read -r x y w < <(window | jq -r '"\(.x) \(.y) \(.w)"')
  grim -g "$((x + w - $1 - 8)),$((y - 22)) 16x16" "$IMAGE"
  for ink in 'blue:r < 0.4 && g < 0.4' 'yellow:r > 0.6 && g > 0.6' 'green:r < 0.4 && g > 0.6'; do
    if (($("$ANDROMEDA_PIXEL_PROBE" "$IMAGE" count "${ink#*:} && b $([[ $ink == blue* ]] && echo '> 0.8' || echo '< 0.4')") > 3)); then
      echo "${ink%%:*}"
      return
    fi
  done
  echo bar
}

expect_slots() {
  local offset expected actual
  "$ANDROMEDA" settle > /dev/null
  for pair in "$@"; do
    offset=${pair%%=*} expected=${pair#*=}
    actual=$(slot "$offset")
    if [[ $actual != "$expected" ]]; then
      echo "expected $expected at $offset px from the right edge, got $actual: $(window)"
      exit 1
    fi
  done
}

env XDG_DECORATION=server "$ANDROMEDA_FRACTIONAL_CLIENT" "$TITLE" 480 300 > "$ANDROMEDA_RUNTIME_DIR/window.log" 2>&1 &
await_field "$TITLE" floating true
await_field "$TITLE" title_bar true
id=$(window | jq -r .id)

# Default buttons from the title outward: minimize, maximize, close.
expect_slots 24=green 56=yellow 88=blue

# Clicking minimize hides the window; naming it brings it back.
"$ANDROMEDA_POINTER_CLIENT" 1280 720 move 565 95 click 272
await_field "$TITLE" minimized true
"$ANDROMEDA" msg "window-focus:$id" > /dev/null
await_field "$TITLE" minimized false

# A tiled window can minimize too, so its bar keeps the minimize button.
"$ANDROMEDA" msg window-toggle-floating > /dev/null
await_field "$TITLE" floating false
expect_slots 24=green 56=yellow 88=blue

# A rule keeping only close replaces the configured buttons on reload.
cat >> "$ANDROMEDA_CONFIG" <<'EOF'
[[window_rule]]
match.title = "^ssd-buttons$"
title_bar_buttons = ["close"]
EOF
"$ANDROMEDA" msg config-reload > /dev/null
expect_slots 24=green 56=bar

echo "the minimize button minimizes a floating window, tiled bars keep it, and title_bar_buttons rules apply live"
