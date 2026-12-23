#!/usr/bin/env bash
# Every glass shape of a surface counts toward its density by its area: light glass stays clear while most of it is over
# white, although its small first shape is over black, and thickens fully once that shape is the larger one.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly LAYER_LOG="$ANDROMEDA_RUNTIME_DIR/glass-tone-layer.log"

cat >> "$ANDROMEDA_CONFIG" <<'CONFIG'

[animation]
enabled = false
[appearance.blur]
enabled = true
[colors]
backdrop = "#000000FF"
# The optimized wallpaper cache omits the bottom-layer white surface; live blur samples it.
[[layer_rule]]
match.namespace = "^glass-tone-all-shapes$"
blur_optimized = false
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null

mkfifo "$ANDROMEDA_RUNTIME_DIR/layer.fifo"
env LAYER_CONTROL=1 LAYER_DSK_VERSION=16 LAYER_NAMESPACE=glass-tone-all-shapes "$ANDROMEDA_LAYER_CLIENT" HEADLESS-1 200 \
  < "$ANDROMEDA_RUNTIME_DIR/layer.fifo" > "$LAYER_LOG" 2>&1 &
exec {layer_fd}> "$ANDROMEDA_RUNTIME_DIR/layer.fifo"
await_lines "$LAYER_LOG" ready 1

layer_command() {
  local action=$1 label=$2
  shift 2
  printf '%s %s %s\n' "$action" "$label" "$*" >&"$layer_fd"
  await_lines "$LAYER_LOG" "done $label" 1
}
# The white fill also colours the source surface; the glass samples only the backdrop under it.
layer_command color white FFFFFFFF
layer_command source white-under 300 50
await_lines "$LAYER_LOG" source-mapped 1
layer_command color clear 00000000
layer_command dsk-set light-tint 8 1 1 1 0.5
layer_command dsk-shape a-liquid 6 1 1 0 0
layer_command dsk-shape a-tint 8 1 1 1 0.5
layer_command dsk-shape a-clip 3 10 10 20 20
layer_command dsk-new-shape b
layer_command dsk-shape b-liquid 6 1 1 0 0
layer_command dsk-shape b-tint 8 1 1 1 0.5
layer_command dsk-shape b-clip 3 320 60 60 30
density_is() { awk -v op="$1" -v t="$2" '$1 == "dsk-density" { v = $2 } END { exit !(v != "" && (op == "<" ? v < t : v > t)) }' "$LAYER_LOG"; }
expect_density() {
  await_until 60 0.1 density_is "$1" "$2" || {
    echo "$3: want density $1 $2, got $(grep dsk-density "$LAYER_LOG" | tr '\n' ' ')"
    exit 1
  }
}
expect_density '<' 0.01 "a 20x20 shape over black beside a 60x30 shape over white"
layer_command dsk-shape a-grown 3 10 10 200 80
expect_density '>' 0.99 "a 200x80 shape over black beside a 60x30 shape over white"
echo "ok: the density follows what lies behind most of the glass"
