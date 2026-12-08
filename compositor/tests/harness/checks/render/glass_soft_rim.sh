#!/usr/bin/env bash
# dsk_shape_v1 soft_rim (v26): the shape's rim changes (one wide reflection, no hairline, no shade); its middle, its
# coverage and a second shape without the property stay pixel-identical, and 0 brings the standard rim back.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly LAYER_LOG="$ANDROMEDA_RUNTIME_DIR/glass-soft-rim-layer.log"
readonly BASE="$ANDROMEDA_RUNTIME_DIR/glass-soft-rim-base.png"
readonly SHOT="$ANDROMEDA_RUNTIME_DIR/glass-soft-rim.png"

cat >> "$ANDROMEDA_CONFIG" <<'CONFIG'

[animation]
enabled = false
[appearance.blur]
enabled = true
[colors]
backdrop = "#00FF00FF"
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null

mkfifo "$ANDROMEDA_RUNTIME_DIR/layer.fifo"
env LAYER_CONTROL=1 LAYER_DSK_VERSION=26 "$ANDROMEDA_LAYER_CLIENT" HEADLESS-1 200 \
  < "$ANDROMEDA_RUNTIME_DIR/layer.fifo" > "$LAYER_LOG" 2>&1 &
exec {layer_fd}> "$ANDROMEDA_RUNTIME_DIR/layer.fifo"
await_lines "$LAYER_LOG" ready 1

layer_command() {
  local action=$1 label=$2
  shift 2
  printf '%s %s %s\n' "$action" "$label" "$*" >&"$layer_fd"
  await_lines "$LAYER_LOG" "done $label" 1
}
shoot() {
  "$ANDROMEDA" settle > /dev/null
  grim -o HEADLESS-1 "$1"
}
# Pixels of the region that differ from the base shot.
changed() {
  local _ n
  read -r _ n < <("$ANDROMEDA_PIXEL_PROBE" "$SHOT" diff "$BASE" "$1")
  echo "$n"
}
expect_same() {
  local n
  n=$(changed "$1")
  ((n == 0)) || { echo "$2 changed with soft_rim $3: $n pixels in $1"; exit 1; }
}
expect_changed() {
  local n
  n=$(changed "$1")
  ((n > 0)) || { echo "$2 did not change with soft_rim $3 ($1)"; exit 1; }
}

layer_command color clear 00000000
# Two 200 x 60 shapes with radius 12: B at (500, 40) never soft, then A at (100, 40), which later commands set.
for shape in b a; do
  [[ $shape == a ]] && layer_command dsk-new-shape a
  x=$([[ $shape == a ]] && echo 100 || echo 500)
  layer_command dsk-shape "$shape-tint" 8 1 1 1 0.2
  layer_command dsk-shape "$shape-rim" 6 0 1 0 0
  layer_command dsk-shape "$shape-clip" 3 "$x" 40 200 60
  layer_command dsk-shape "$shape-radius" 4 12 0 0 0
done
shoot "$BASE"

unchanged_around_a() {
  expect_same 200x35+100+0 "above shape A" "$1"
  expect_same 200x60+100+100 "below shape A" "$1"
  expect_same 95x200+0+0 "left of shape A" "$1"
  expect_same 95x200+305+0 "right of shape A" "$1"
  expect_same 200x60+500+40 "shape B" "$1"
}

layer_command dsk-shape a-soft 17 1 0 0 0
shoot "$SHOT"
expect_changed 200x4+100+40 "the top rim of shape A" 1
expect_changed 200x4+100+96 "the bottom rim of shape A" 1
expect_same 40x10+180+65 "the middle of shape A" 1
unchanged_around_a 1

layer_command dsk-shape a-standard 17 0 0 0 0
shoot "$SHOT"
expect_same 800x200+0+0 "the surface" 0
echo "ok: soft_rim changes only the rim of its shape"

# A client that bound version 25 must not use the version 26 property.
readonly OLD_LOG="$ANDROMEDA_RUNTIME_DIR/glass-soft-rim-v25.log"
mkfifo "$ANDROMEDA_RUNTIME_DIR/old.fifo"
env LAYER_CONTROL=1 LAYER_DSK_VERSION=25 "$ANDROMEDA_LAYER_CLIENT" HEADLESS-1 40 \
  < "$ANDROMEDA_RUNTIME_DIR/old.fifo" > "$OLD_LOG" 2>&1 &
exec {old_fd}> "$ANDROMEDA_RUNTIME_DIR/old.fifo"
await_lines "$OLD_LOG" ready 1
printf 'dsk-shape bad 17 1 0 0 0\n' >&"$old_fd"
await_lines "$OLD_LOG" protocol-error 1
echo "ok: a version 25 client gets a protocol error for soft_rim"
