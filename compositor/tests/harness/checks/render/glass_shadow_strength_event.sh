#!/usr/bin/env bash
# dsk_surface_v1.shadow_strength follows how much the glass's backdrop threatens white ink: none over black, full over
# a white and black edge, partial over uniform grey, full over uniform white. The shell's halos and shadows follow it.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly LAYER_LOG="$ANDROMEDA_RUNTIME_DIR/glass-shadow-layer.log"

cat >> "$ANDROMEDA_CONFIG" <<'CONFIG'

[animation]
enabled = false
[appearance.blur]
enabled = true
optimized = true
[colors]
backdrop = "#000000FF"
[[window_rule]]
match.title = "^white"
default_floating = true
default_position = { x = 0, y = 0, anchor = "top_left" }
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null

mkfifo "$ANDROMEDA_RUNTIME_DIR/layer.fifo"
env LAYER_CONTROL=1 LAYER_DSK_VERSION=16 LAYER_NAMESPACE=glass-shadow-strength-event "$ANDROMEDA_LAYER_CLIENT" HEADLESS-1 0 overlay-layer \
  < "$ANDROMEDA_RUNTIME_DIR/layer.fifo" > "$LAYER_LOG" 2>&1 &
exec {layer_fd}> "$ANDROMEDA_RUNTIME_DIR/layer.fifo"
await_lines "$LAYER_LOG" ready 1

layer_command() {
  local action=$1 label=$2
  shift 2
  printf '%s %s %s\n' "$action" "$label" "$*" >&"$layer_fd"
  await_lines "$LAYER_LOG" "done $label" 1
}
last_shadow() { awk '$1 == "dsk-shadow" { v = $2 } END { print v == "" ? "none" : v }' "$LAYER_LOG"; }
shadow_is() { [[ $(last_shadow) == "$1" ]]; }
expect_shadow() {
  if ! await_until 60 0.1 shadow_is "$1"; then
    echo "$2 did not report shadow strength $1: $(grep dsk-shadow "$LAYER_LOG" | tr '\n' ' ')"
    exit 1
  fi
}
# The glass in the 200x200 corner of the output samples the windows under it, not its own buffer.
layer_command color clear 00000000
layer_command dsk-set liquid 6 1 1 0 1
layer_command dsk-set dark-tint 8 0.1 0.1 0.1 0.5
layer_command dsk-shape a-liquid 6 1 1 0 0
layer_command dsk-shape a-tint 8 0.1 0.1 0.1 0.5
layer_command dsk-shape a-clip 3 50 50 100 50
expect_shadow 0.00 "glass over the black backdrop"

OPAQUE=1 FILL_COLOR=0xFFFFFFFF "$ANDROMEDA_UNMAP_CLIENT" white-edge 100 400 > "$ANDROMEDA_RUNTIME_DIR/edge.log" 2>&1 &
edge_pid=$!
await_lines "$ANDROMEDA_RUNTIME_DIR/edge.log" mapped 1
expect_shadow 1.00 "glass over a white and black edge"

kill "$edge_pid"
OPAQUE=1 FILL_COLOR=0xFF808080 "$ANDROMEDA_UNMAP_CLIENT" white 600 400 > "$ANDROMEDA_RUNTIME_DIR/grey.log" 2>&1 &
await_lines "$ANDROMEDA_RUNTIME_DIR/grey.log" mapped 1
shadow_partial() { awk -v s="$(last_shadow)" 'BEGIN { exit !(s + 0 > 0.05 && s + 0 < 0.95) }'; }
if ! await_until 60 0.1 shadow_partial; then
  echo "glass over uniform grey did not report a partial shadow strength: $(grep dsk-shadow "$LAYER_LOG" | tr '\n' ' ')"
  exit 1
fi
OPAQUE=1 FILL_COLOR=0xFFFFFFFF "$ANDROMEDA_UNMAP_CLIENT" white 600 400 > "$ANDROMEDA_RUNTIME_DIR/white.log" 2>&1 &
await_lines "$ANDROMEDA_RUNTIME_DIR/white.log" mapped 1
expect_shadow 1.00 "glass over uniform white"
