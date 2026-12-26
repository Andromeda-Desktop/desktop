#!/usr/bin/env bash
# Glass never reads the screen corners: under a blurred glass shape that covers the top-right corner, turning
# [screen_corners] on changes exactly as many pixels of the corner's square as it does over the bare backdrop, and none
# of the glass outside that square.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly LAYER_LOG="$ANDROMEDA_RUNTIME_DIR/screen-corners-glass-layer.log"
readonly GLASS_OFF="$ANDROMEDA_RUNTIME_DIR/screen-corners-glass-off.png"
readonly GLASS_ON="$ANDROMEDA_RUNTIME_DIR/screen-corners-glass-on.png"
readonly BARE_OFF="$ANDROMEDA_RUNTIME_DIR/screen-corners-bare-off.png"
readonly BARE_ON="$ANDROMEDA_RUNTIME_DIR/screen-corners-bare-on.png"
readonly OUTPUT_W=1280
readonly SIZE=32
readonly SQUARE="${SIZE}x${SIZE}+$((OUTPUT_W - SIZE))+0"

cat >> "$ANDROMEDA_CONFIG" <<CONFIG

[animation]
enabled = false
[appearance.blur]
enabled = true
[colors]
backdrop = "#00FF00FF"
[screen_corners]
enabled = false
size = $SIZE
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
# Pixels of a region that differ between two shots.
differing() {
  local _ n
  read -r _ n < <("$ANDROMEDA_PIXEL_PROBE" "$1" diff "$2" "$3")
  echo "$n"
}

# A 240 x 120 glass shape whose top-right corner is the output's.
layer_command color clear 00000000
layer_command dsk-shape tint 8 1 1 1 0.2
layer_command dsk-shape clip 3 $((OUTPUT_W - 240)) 0 240 120
layer_command dsk-shape radius 4 12 0 0 0
shoot "$GLASS_OFF"
"$ANDROMEDA" config set screen_corners.enabled true > /dev/null
shoot "$GLASS_ON"
layer_command dsk-shape away 3 0 0 240 120
shoot "$BARE_ON"
"$ANDROMEDA" config set screen_corners.enabled false > /dev/null
shoot "$BARE_OFF"

read -r r g b < <("$ANDROMEDA_PIXEL_PROBE" "$GLASS_ON" pixel $((OUTPUT_W - 1)) 0)
if ((r > 5 || g > 5 || b > 5)); then
  echo "the top-right output pixel is not black over the glass: rgb $r $g $b"
  exit 1
fi

mask=$(differing "$BARE_ON" "$BARE_OFF" "$SQUARE")
under_glass=$(differing "$GLASS_ON" "$GLASS_OFF" "$SQUARE")
if ((mask == 0 || under_glass != mask)); then
  echo "the corner changed $under_glass pixels of its square under the glass and $mask over the bare backdrop"
  exit 1
fi
for region in "$((240 - SIZE))x120+$((OUTPUT_W - 240))+0" "${SIZE}x$((120 - SIZE))+$((OUTPUT_W - SIZE))+$SIZE"; do
  # Glass under a corner computes its outline, whole glass reads it from its map: the two may round apart by one step.
  read -r largest n < <("$ANDROMEDA_PIXEL_PROBE" "$GLASS_ON" diff "$GLASS_OFF" "$region")
  if ((largest > 1)); then
    echo "the glass changed outside the corner's square when corners turned on: by $largest on $n pixels in $region"
    exit 1
  fi
done
echo "the corner covers the same $mask pixels under glass as over the bare backdrop; the rest of the glass is unchanged"
