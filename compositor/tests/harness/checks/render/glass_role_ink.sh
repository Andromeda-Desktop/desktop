#!/usr/bin/env bash
# dsk_surface_v1 role glass (v32): bar glass takes its ink from the backdrop, tells the client, and draws inside the
# brightness range of that ink; menu glass follows the colour scheme over the same backdrop.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly LOG="$ANDROMEDA_RUNTIME_DIR/glass-role.log"
readonly FIFO="$ANDROMEDA_RUNTIME_DIR/glass-role.fifo"
readonly SHOT="$ANDROMEDA_RUNTIME_DIR/glass-role.png"
readonly FACE="100x16+150+32"

cat >> "$ANDROMEDA_CONFIG" <<'CONFIG'

[animation]
enabled = false
[appearance]
scheme = "dark"
[appearance.blur]
enabled = true
[colors]
backdrop = "#FFFFFFFF"
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null

mkfifo "$FIFO"
exec {layer_fd}<> "$FIFO"
env LAYER_CONTROL=1 LAYER_DSK_VERSION=32 "$ANDROMEDA_LAYER_CLIENT" HEADLESS-1 100 <&"$layer_fd" > "$LOG" 2>&1 &
client=$!
trap 'kill "$client" 2> /dev/null || true' EXIT
await_lines "$LOG" ready 1

layer() {
  local action=$1 label=$2
  shift 2
  printf '%s %s %s\n' "$action" "$label" "$*" >&"$layer_fd"
  await_lines "$LOG" "done $label" 1
}
face() {
  "$ANDROMEDA" settle
  grim -o HEADLESS-1 "$SHOT"
  "$ANDROMEDA_PIXEL_PROBE" "$SHOT" mean "$FACE" | awk '{ print ($1 + $2 + $3) / 765 }'
}
within() { awk -v v="$1" -v lo="$2" -v hi="$3" 'BEGIN { exit !(v >= lo && v <= hi) }'; }

readonly CLIP=3 RADIUS=4 ROLE=18
layer color clear 00000000
layer dsk-shape clip "$CLIP" 100 20 200 40
layer dsk-shape radius "$RADIUS" 20 0 0 0
layer dsk-shape bar "$ROLE" 1 1 0 0

await_lines "$LOG" "dsk-ink shape black 0" 1
bright=$(face)
within "$bright" 0.6 0.97 || {
  echo "bar glass over white draws $bright, want 0.6 to 0.97"
  exit 1
}

sed -i 's/^backdrop = "#FFFFFFFF"$/backdrop = "#000000FF"/' "$ANDROMEDA_CONFIG"
"$ANDROMEDA" msg config-reload > /dev/null
await_lines "$LOG" "dsk-ink shape white 1" 1
dark=$(face)
within "$dark" 0.06 0.35 || {
  echo "bar glass over black draws $dark, want 0.06 to 0.35"
  exit 1
}

layer dsk-shape menu "$ROLE" 4 4 0 0
sed -i 's/^scheme = "dark"$/scheme = "light"/' "$ANDROMEDA_CONFIG"
"$ANDROMEDA" msg config-reload > /dev/null
await_lines "$LOG" "dsk-ink shape black 1" 1
menu=$(face)
within "$menu" 0.4 0.98 || {
  echo "light menu glass over black draws $menu, want 0.4 to 0.98"
  exit 1
}
echo "ok: bar over white $bright, bar over black $dark, light menu over black $menu"
