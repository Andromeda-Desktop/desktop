#!/usr/bin/env bash
# Screen corners are drawn by the compositor above every surface: with [screen_corners] on, the four output corner
# pixels are black over a fullscreen white window and an overlay layer surface, and the output centre is not.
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

[screen_corners]
enabled = true
size = 32
CONF
"$ANDROMEDA" msg config-reload > /dev/null

mkfifo "$FIFO"
exec {control}<> "$FIFO"
"$CLIENT" alpha <&"$control" > "$ANDROMEDA_RUNTIME_DIR/screen-corners-window.log" 2>&1 &
await_events "$ANDROMEDA_RUNTIME_DIR/screen-corners-window.log" mapped 1 "the white window"
"$ANDROMEDA" msg window-toggle-fullscreen > /dev/null

"$ANDROMEDA_LAYER_CLIENT" HEADLESS-1 0 overlay-layer > "$ANDROMEDA_RUNTIME_DIR/screen-corners-layer.log" 2>&1 &
await_lines "$ANDROMEDA_RUNTIME_DIR/screen-corners-layer.log" ready 1
"$ANDROMEDA" settle > /dev/null

grim "$SHOT"

corner_pixels=("0 0" "$((OUTPUT_W - 1)) 0" "0 $((OUTPUT_H - 1))" "$((OUTPUT_W - 1)) $((OUTPUT_H - 1))")
for point in "${corner_pixels[@]}"; do
  read -r r g b < <("$ANDROMEDA_PIXEL_PROBE" "$SHOT" pixel $point)
  if ((r > 5 || g > 5 || b > 5)); then
    echo "output pixel $point is not black over the window and layer: rgb $r $g $b"
    exit 1
  fi
done

read -r r g b < <("$ANDROMEDA_PIXEL_PROBE" "$SHOT" pixel $((OUTPUT_W / 2)) $((OUTPUT_H / 2)))
if ((r < 200 || g < 200 || b < 200)); then
  echo "the output centre is not the white window: rgb $r $g $b"
  exit 1
fi
echo "all four output corners are black above a fullscreen window and an overlay layer surface"
