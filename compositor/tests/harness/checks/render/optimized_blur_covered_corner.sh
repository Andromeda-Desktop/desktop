#!/usr/bin/env bash
# A still screen commits nothing while an opaque window covers the screen's top-left corner: after a wallpaper change
# under glass, the stored blur is finished once, not asked for again every few seconds.
set -euo pipefail

source "$ANDROMEDA_HARNESS_LIB"

readonly LAYER_LOG="$ANDROMEDA_RUNTIME_DIR/covered-layer.log"
readonly WINDOW_SECONDS=5

cat >> "$ANDROMEDA_CONFIG" <<'EOF'

[animation]
enabled = false
[appearance]
border_width = 0
corner_radius = 0
[appearance.shadow]
enabled = false
[appearance.blur]
enabled = true
optimized = true
passes = 2
radius = 4
[[window_rule]]
match.title = "^covered-glass$"
default_floating = true
default_position = { x = 700, y = 300, anchor = "top_left" }
blur = true
blur_optimized = true
[[window_rule]]
match.title = "^covered-corner$"
default_floating = true
default_position = { x = 0, y = 0, anchor = "top_left" }
EOF
"$ANDROMEDA" msg config-reload > /dev/null

mkfifo "$ANDROMEDA_RUNTIME_DIR/layer.fifo"
env LAYER_CONTROL=1 "$ANDROMEDA_LAYER_CLIENT" HEADLESS-1 0 \
  < "$ANDROMEDA_RUNTIME_DIR/layer.fifo" > "$LAYER_LOG" 2>&1 &
exec {layer_fd}> "$ANDROMEDA_RUNTIME_DIR/layer.fifo"
await_lines "$LAYER_LOG" ready 1

env TRANSLUCENT_CONTENT=1 "$ANDROMEDA_SUBSURFACE_CLIENT" covered-glass 300 200 \
  > "$ANDROMEDA_RUNTIME_DIR/covered-glass.log" 2>&1 &
await_lines "$ANDROMEDA_RUNTIME_DIR/covered-glass.log" mapped 1
env OPAQUE_CONTENT=1 "$ANDROMEDA_SUBSURFACE_CLIENT" covered-corner 400 300 \
  > "$ANDROMEDA_RUNTIME_DIR/covered-corner.log" 2>&1 &
await_lines "$ANDROMEDA_RUNTIME_DIR/covered-corner.log" mapped 1
"$ANDROMEDA" settle > /dev/null

corner=$("$ANDROMEDA" windows --json | jq -c '.[] | select(.title == "covered-corner") | [.x, .y]')
[[ $corner == "[0,0]" ]] || { echo "the opaque window is at $corner, not over the corner"; exit 1; }

printf 'color green FF00FF00\n' >&"$layer_fd"
await_lines "$LAYER_LOG" "done green callbacks 1" 1
"$ANDROMEDA" settle > /dev/null

commits() { "$ANDROMEDA" output-commits --json | jq -r '."HEADLESS-1" // .ok."HEADLESS-1"'; }
sleep 3 # real time: the stored blur is finished after 2 s without a frame
before=$(commits)
sleep "$WINDOW_SECONDS" # real time: nothing may commit within the window
idle=$(($(commits) - before))
if ((idle != 0)); then
  echo "a still screen with a covered corner committed $idle times in $WINDOW_SECONDS s"
  exit 1
fi

echo "a still screen with a covered corner: 0 commits in $WINDOW_SECONDS s"
