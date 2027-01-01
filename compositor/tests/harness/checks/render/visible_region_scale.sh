#!/usr/bin/env bash
# A surface that names its visible region while it is drawn small shows all of it once its scale animation has ended,
# without another commit; what lies outside the region stays cut.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly LAYER_LOG="$ANDROMEDA_RUNTIME_DIR/visible-region-scale.log"
readonly SCREENSHOT="$ANDROMEDA_RUNTIME_DIR/visible-region-scale.png"

mkfifo "$ANDROMEDA_RUNTIME_DIR/layer.fifo"
env LAYER_CONTROL=1 LAYER_DSK_VERSION=8 "$ANDROMEDA_LAYER_CLIENT" HEADLESS-1 200 \
  < "$ANDROMEDA_RUNTIME_DIR/layer.fifo" > "$LAYER_LOG" 2>&1 &
exec {layer_fd}> "$ANDROMEDA_RUNTIME_DIR/layer.fifo"
await_lines "$LAYER_LOG" ready 1

layer_command() {
  local action=$1 label=$2
  shift 2
  printf '%s %s %s\n' "$action" "$label" "$*" >&"$layer_fd"
  await_lines "$LAYER_LOG" "done $label" 1
}
red() {
  local r g b
  read -r r g b < <("$ANDROMEDA_PIXEL_PROBE" "$SCREENSHOT" pixel "$1" "$2")
  ((r >= 200 && g <= 55 && b <= 55))
}

layer_command color red FFFF0000
# property 1 = scale, curve 1 = spring_standard
layer_command dsk-set half 1 0.5 0 0 0
layer_command dsk-visible most 0 0 1280 150
layer_command dsk-animate grow 1 1 1 1 0 0 0
await_lines "$LAYER_LOG" 'dsk-done 1 0' 1
"$ANDROMEDA" settle > /dev/null
grim -o HEADLESS-1 "$SCREENSHOT"
red 1200 100 || { echo "the grown surface is cut at the size it had (1200, 100)"; exit 1; }
red 1200 140 || { echo "the grown surface is cut at the height it had (1200, 140)"; exit 1; }
if red 600 170; then
  echo "the surface shows outside its visible region (600, 170)"
  exit 1
fi
