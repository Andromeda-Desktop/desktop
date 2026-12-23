#!/usr/bin/env bash
# Frozen-clock frames of three reflows: a column opening between two others grows in its own slot and never crosses the
# focused window; a tile that floats leaves neighbours that glide; a workspace that changed while hidden slides in
# already settled.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

cat >> "$ANDROMEDA_CONFIG" <<'CONFIG'
[colors]
backdrop = "#000000FF"
[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0
[layout.scrolling]
default_extent_fraction = 0.5
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null
"$ANDROMEDA" clock-freeze > /dev/null
readonly SHOT="$ANDROMEDA_RUNTIME_DIR/frame.png"
readonly RED='r > 0.6 && g < 0.3 && b < 0.3' GREEN='g > 0.6 && r < 0.3 && b < 0.3'
advance() { "$ANDROMEDA" clock-advance "$1" > /dev/null; }
declare -A pid
open() {
  FILL_COLOR=$2 FOLLOW_CONFIGURES=1 "$ANDROMEDA_UNMAP_CLIENT" "$1" 400 300 > "$ANDROMEDA_RUNTIME_DIR/$1.log" 2>&1 &
  pid[$1]=$!
  await_events "$ANDROMEDA_RUNTIME_DIR/$1.log" mapped 1
}
count() { grim "$SHOT"; "$ANDROMEDA_PIXEL_PROBE" "$SHOT" count "$1"; }
bbox() { grim "$SHOT"; "$ANDROMEDA_PIXEL_PROBE" "$SHOT" bbox "$1"; }
closed() {
  for _ in $(seq 60); do
    [[ $("$ANDROMEDA" windows --json | jq length) == "$1" ]] && return 0
    sleep 0.05
  done
  return 1
}

for window in one:0xFF0000FF two:0xFF00FF00 three:0xFFFFFF00; do
  open "${window%:*}" "${window#*:}"
  advance 2000
done
"$ANDROMEDA" msg window-focus-left > /dev/null
advance 2000
whole=$(count "$GREEN")
open between 0xFFFF0000
for frame in $(seq 8); do
  advance 32
  seen=$(count "$GREEN")
  if ((seen * 100 < whole * 97)); then
    echo "frame $frame: the opening window covers the focused one ($seen of $whole pixels left)"
    exit 1
  fi
done
advance 2000

"$ANDROMEDA" msg window-focus-left > /dev/null
advance 2000
grim "$ANDROMEDA_RUNTIME_DIR/before.png"
rest=$(bbox "$RED")
"$ANDROMEDA" msg window-toggle-floating > /dev/null
advance 16
first=$(bbox "$RED")
advance 2000
last=$(bbox "$RED")
[[ $rest != "$last" ]] || { echo "setup: floating a tile moved no neighbour ($rest)"; exit 1; }
[[ $first != "$last" ]] || { echo "the neighbour jumped from $rest to $last in one frame"; exit 1; }
for title in one two three between; do kill "${pid[$title]}"; done
closed 0
advance 2000

"$ANDROMEDA" msg workspace-set-layout:dwindle > /dev/null
open stays 0xFFFF0000
advance 2000
open leaves 0xFF00FF00
advance 2000
"$ANDROMEDA" msg workspace-switch:2 > /dev/null
advance 2000
kill "${pid[leaves]}"
closed 1
advance 2000
"$ANDROMEDA" msg workspace-switch:1 > /dev/null
for frame in 1 2 3; do
  advance 48
  box=$(bbox "$RED")
  read -r _ _ width _ <<< "$box"
  if [[ $width != 1264 ]]; then
    echo "frame $frame: the window is still resizing inside the incoming workspace: $box"
    exit 1
  fi
done
