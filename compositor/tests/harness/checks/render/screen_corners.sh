#!/usr/bin/env bash
# With [screen_corners] on, the four output corner pixels are black over the desktop and an overlay layer surface. A
# fullscreen window hides them, and they return when it leaves fullscreen or its workspace is hidden.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly CLIENT="${ANDROMEDA_SURFACE_PROTOCOLS_CLIENT:-./build-debug/tests/surface-protocols-client}"
readonly SHOT="$ANDROMEDA_RUNTIME_DIR/screen-corners.png"
readonly FIFO="$ANDROMEDA_RUNTIME_DIR/screen-corners-control"
readonly OUTPUT_W=1280
readonly OUTPUT_H=720

cat >> "$ANDROMEDA_CONFIG" <<'CONF'

[animation]
enabled = false

[colors]
backdrop = "#FFFFFFFF"

[screen_corners]
enabled = true
size = 32
CONF
"$ANDROMEDA" msg config-reload > /dev/null

mkfifo "$FIFO"
exec {control}<> "$FIFO"
"$CLIENT" alpha <&"$control" > "$ANDROMEDA_RUNTIME_DIR/screen-corners-window.log" 2>&1 &
await_events "$ANDROMEDA_RUNTIME_DIR/screen-corners-window.log" mapped 1 "the white window"

"$ANDROMEDA_LAYER_CLIENT" HEADLESS-1 0 overlay-layer > "$ANDROMEDA_RUNTIME_DIR/screen-corners-layer.log" 2>&1 &
await_lines "$ANDROMEDA_RUNTIME_DIR/screen-corners-layer.log" ready 1

corner_pixels=("0 0" "$((OUTPUT_W - 1)) 0" "0 $((OUTPUT_H - 1))" "$((OUTPUT_W - 1)) $((OUTPUT_H - 1))")
expect_corners() {
  local want=$1 reason=$2 point r g b got
  "$ANDROMEDA" settle > /dev/null
  grim "$SHOT"
  for point in "${corner_pixels[@]}"; do
    read -r r g b < <("$ANDROMEDA_PIXEL_PROBE" "$SHOT" pixel $point)
    # Without the corner a pixel shows the white window or the red layer surface.
    got=mixed
    if ((r <= 5 && g <= 5 && b <= 5)); then got=black; fi
    if ((r >= 200)); then got=clear; fi
    if [[ $got != "$want" ]]; then
      echo "$reason: output pixel $point is rgb $r $g $b, expected $want"
      exit 1
    fi
  done
}

expect_corners black "over the desktop and an overlay layer surface"
"$ANDROMEDA" msg window-toggle-fullscreen > /dev/null
expect_corners clear "over a fullscreen window"
"$ANDROMEDA" msg workspace-switch:2 > /dev/null
expect_corners black "with the fullscreen window on a hidden workspace"
"$ANDROMEDA" msg workspace-switch:1 > /dev/null
expect_corners clear "over the fullscreen window shown again"
"$ANDROMEDA" msg window-toggle-fullscreen > /dev/null
expect_corners black "after the window left fullscreen"
echo "the screen corners cover the desktop and layers, and hide over a fullscreen window"
