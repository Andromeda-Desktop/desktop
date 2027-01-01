#!/usr/bin/env bash
# harness: frame-log
# A window that changes only its content draws what lies under its rounded corners from saved tiles. The picture is the
# one a full draw gives, and a change under the corners shows at once.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"
fail() { echo "$1"; exit 1; }

cat >> "$ANDROMEDA_CONFIG" <<'CONFIG'

[animation]
enabled = false
[appearance]
corner_radius = 24
[[window_rule]]
match.title = "^below$"
default_floating = true
default_position = { x = 0, y = 0, anchor = "top_left" }
[[window_rule]]
match.title = "^above$"
default_floating = true
default_position = { x = 100, y = 100, anchor = "top_left" }
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null

declare -A fd count
open_window() {
  local title=$1 width=$2 height=$3 fill=$4
  mkfifo "$ANDROMEDA_RUNTIME_DIR/$title.fifo"
  exec {fd[$title]}<> "$ANDROMEDA_RUNTIME_DIR/$title.fifo"
  OPAQUE=1 REPAINT_ON_STDIN=1 FILL_COLOR=$fill "$ANDROMEDA_UNMAP_CLIENT" "$title" "$width" "$height" \
    < "$ANDROMEDA_RUNTIME_DIR/$title.fifo" > "$ANDROMEDA_RUNTIME_DIR/$title.log" 2>&1 &
  await_lines "$ANDROMEDA_RUNTIME_DIR/$title.log" mapped 1
  count[$title]=0
}
repaint() {
  local title=$1 color=$2
  echo "$color" >&"${fd[$title]}"
  count[$title]=$((count[$title] + 1))
  await_lines "$ANDROMEDA_RUNTIME_DIR/$title.log" repainted "${count[$title]}"
  "$ANDROMEDA" settle > /dev/null
}
play() {
  for _ in $(seq 8); do repaint above R; done
}
# The last column counts the draws of corner tiles.
tile_draws() {
  tail -n +"$1" "$ANDROMEDA_FRAME_LOG" | awk '$2 == "HEADLESS-1" { n += $NF } END { print n + 0 }'
}
corner() { "$ANDROMEDA_PIXEL_PROBE" "$1" pixel 101 101; }

open_window below 800 600 0xFF00FF00
open_window above 300 200 0xFFFF0000
"$ANDROMEDA" settle > /dev/null

start=$(($(wc -l < "$ANDROMEDA_FRAME_LOG") + 1))
play
grim "$ANDROMEDA_RUNTIME_DIR/tiles.png"
draws=$(tile_draws "$start")
((draws >= 3)) || fail "8 repaints drew the corners from tiles $draws times"
read -r r g b < <(corner "$ANDROMEDA_RUNTIME_DIR/tiles.png")
((g > 150 && r < 100 && b < 100)) || fail "under the corner: $r $g $b instead of the green window"

repaint below B
play
grim "$ANDROMEDA_RUNTIME_DIR/changed.png"
read -r r g b < <(corner "$ANDROMEDA_RUNTIME_DIR/changed.png")
((b > 150 && r < 100 && g < 100)) || fail "the corner kept the old colour of the window under it: $r $g $b"

# The frame that shows the new colour of the window below draws everything.
repaint below G
grim "$ANDROMEDA_RUNTIME_DIR/full.png"
differs=$(magick compare -metric AE "$ANDROMEDA_RUNTIME_DIR/tiles.png" "$ANDROMEDA_RUNTIME_DIR/full.png" null: 2>&1 || true)
[[ ${differs%% *} == 0 ]] || fail "$differs pixels differ between saved tiles and a full draw"
