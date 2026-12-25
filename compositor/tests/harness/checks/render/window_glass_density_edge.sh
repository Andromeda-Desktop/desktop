#!/usr/bin/env bash
# Glass measures its backdrop as the blur shows it: a window beside the glass, within the blur's reach, counts. The
# measurement follows when that window changes, though nothing under the glass itself does.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly GLASS_LOG="$ANDROMEDA_RUNTIME_DIR/glass.log"
readonly WINDOW_LOG="$ANDROMEDA_RUNTIME_DIR/window.log"

cat >> "$ANDROMEDA_CONFIG" <<'CONFIG'

[appearance]
scheme = "dark"
window_glass_tint = 0.5
[animation]
enabled = false
[appearance.blur]
enabled = true
[[window_rule]]
match.app_id = "^density-edge$"
blur = true
blur_optimized = false
default_floating = true
default_position = { x = 100, y = 300, anchor = "top_left" }
[[window_rule]]
match.title = "^density-window$"
default_floating = true
default_position = { x = 142, y = 100, anchor = "top_left" }
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null

mkfifo "$ANDROMEDA_RUNTIME_DIR/window.fifo"
exec {window_fd}<> "$ANDROMEDA_RUNTIME_DIR/window.fifo"
FILL_COLOR=0xFF787878 "$ANDROMEDA_UNMAP_CLIENT" density-behind 1280 720 > /dev/null 2>&1 &
await_count 1
FILL_COLOR=0xFFFFFFFF REPAINT_ON_STDIN=1 REPAINT_WITHOUT_FRAME=1 "$ANDROMEDA_UNMAP_CLIENT" density-window 600 440 \
  <&"$window_fd" > "$WINDOW_LOG" 2>&1 &
await_count 2
env DSK_DENSITY=1 TRANSLUCENT_CONTENT=1 "$ANDROMEDA_SUBSURFACE_CLIENT" density-edge 40 40 > "$GLASS_LOG" 2>&1 &
await_lines "$GLASS_LOG" "dsk-density 0.46" 1
sleep 0.3 # real time: glass measures its backdrop at most once in 100 ms

echo B >&"$window_fd"
if ! await_lines "$GLASS_LOG" "dsk-density 0.18" 1; then
  echo "a darker window beside the glass left its density at $(tail -n 1 "$GLASS_LOG")"
  exit 1
fi
