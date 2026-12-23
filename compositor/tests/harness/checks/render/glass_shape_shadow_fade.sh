#!/usr/bin/env bash
# The shadow of a dsk_shape_v1 fades with its surface: weaker at half the surface's opacity, gone at none.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly LAYER_LOG="$ANDROMEDA_RUNTIME_DIR/glass-shape-shadow.log"
readonly SCREENSHOT="$ANDROMEDA_RUNTIME_DIR/glass-shape-shadow.png"

cat >> "$ANDROMEDA_CONFIG" <<'CONFIG'

[animation]
enabled = false
[colors]
backdrop = "#FFFFFFFF"
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null

mkfifo "$ANDROMEDA_RUNTIME_DIR/layer.fifo"
env LAYER_CONTROL=1 LAYER_DSK_VERSION=18 "$ANDROMEDA_LAYER_CLIENT" HEADLESS-1 200 \
  < "$ANDROMEDA_RUNTIME_DIR/layer.fifo" > "$LAYER_LOG" 2>&1 &
exec {layer_fd}> "$ANDROMEDA_RUNTIME_DIR/layer.fifo"
await_lines "$LAYER_LOG" ready 1

layer_command() {
  local action=$1 label=$2
  shift 2
  printf '%s %s %s\n' "$action" "$label" "$*" >&"$layer_fd"
  await_lines "$LAYER_LOG" "done $label callbacks" 1
}
# Red of the white backdrop 6 px under the shape's bottom edge.
backdrop_red() {
  local r
  layer_command dsk-set "$1" 2 "$2" 0 0 0
  "$ANDROMEDA" settle > /dev/null
  grim -o HEADLESS-1 "$SCREENSHOT"
  read -r r _ < <("$ANDROMEDA_PIXEL_PROBE" "$SCREENSHOT" pixel 200 156)
  echo "$r"
}

layer_command color clear 00000000
layer_command dsk-shape clip 3 100 50 200 100
layer_command dsk-shape lift 5 2 0 0 0
full=$(backdrop_red whole 1)
half=$(backdrop_red halved 0.5)
none=$(backdrop_red none 0)
if ((full > 245 || half <= full || none != 255)); then
  echo "the shape's shadow does not fade with its surface: red $full, $half, $none at opacity 1, 0.5, 0"
  exit 1
fi
echo "shape shadow: red $full, $half, $none at surface opacity 1, 0.5, 0"
