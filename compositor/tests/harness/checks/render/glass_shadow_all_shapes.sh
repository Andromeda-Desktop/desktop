#!/usr/bin/env bash
# A surface's shadow strength is the strongest any of its glass shapes needs: a small shape over a white surface
# beside a large shape over black reports what the white one alone gives.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly LAYER_LOG="$ANDROMEDA_RUNTIME_DIR/glass-shadow-all-shapes-layer.log"

cat >> "$ANDROMEDA_CONFIG" <<'CONFIG'

[animation]
enabled = false
[appearance.blur]
enabled = true
[colors]
backdrop = "#000000FF"
# The optimized wallpaper cache omits the bottom-layer white surface; live blur samples it.
[[layer_rule]]
match.namespace = "^glass-shadow-all-shapes$"
blur_optimized = false
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null

mkfifo "$ANDROMEDA_RUNTIME_DIR/layer.fifo"
env LAYER_CONTROL=1 LAYER_DSK_VERSION=16 LAYER_NAMESPACE=glass-shadow-all-shapes "$ANDROMEDA_LAYER_CLIENT" HEADLESS-1 200 \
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
layer_command dsk-set tint 8 1 1 1 0.5
layer_command dsk-shape a-liquid 6 1 1 0 0
layer_command dsk-shape a-tint 8 1 1 1 0.5
layer_command dsk-shape a-clip 3 10 10 150 60
layer_command dsk-new-shape b
layer_command dsk-shape b-liquid 6 1 1 0 0
layer_command dsk-shape b-tint 8 1 1 1 0.5
layer_command dsk-shape b-clip 3 320 60 60 30
last_shadow() { awk '$1 == "dsk-shadow" { v = $2 } END { print v + 0 }' "$LAYER_LOG"; }
# The white shape alone gives about 0.67; an area-weighted mix with the black shape would give about 0.11.
for _ in $(seq 60); do
  awk -v s="$(last_shadow)" 'BEGIN { exit !(s >= 0.50) }' && exit 0
  sleep 0.1
done
echo "a 60x30 shape over white beside a 150x60 shape over black did not report the white one's strength (>= 0.50): $(grep dsk-shadow "$LAYER_LOG" | tr '\n' ' ')"
exit 1
