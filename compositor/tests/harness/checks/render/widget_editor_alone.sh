#!/usr/bin/env bash
# The widget editor (a cover on the bottom layer) shows the desktop alone: windows, a fullscreen one too, and a bar on
# the top layer do not draw while it is mapped, the overview stays shut, and what the bar reserves stays reserved. All
# of it is back when the editor goes, also when its program is killed. A widget then lies again under what came after it.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

cat >> "$ANDROMEDA_CONFIG" <<'CONF'

[animation]
enabled = false
[colors]
backdrop = "#000000FF"
CONF
"$ANDROMEDA" msg config-reload > /dev/null
readonly SHOT="$ANDROMEDA_RUNTIME_DIR/alone.png" LOG="$ANDROMEDA_RUNTIME_DIR/editor.log"

# at X Y: "red", "blue", "green", "black" or "other".
at() {
  local r g b
  read -r r g b _ < <("$ANDROMEDA_PIXEL_PROBE" "$SHOT" mean "10x10+$1+$2")
  if ((r > 200 && g < 60 && b < 60)); then echo red
  elif ((b > 200 && r < 60 && g < 60)); then echo blue
  elif ((g > 200 && r < 60 && b < 60)); then echo green
  elif ((r + g + b < 30)); then echo black
  else echo other; fi
}
# shows WHEN BAR WINDOW CORNER: the colours on the bar, in the middle of the screen and where the editor's square lies.
shows() {
  "$ANDROMEDA" settle > /dev/null
  grim -o HEADLESS-1 "$SHOT"
  local got="$(at 640 30) $(at 640 360) $(at 100 160)"
  [[ $got == "$2 $3 $4" ]] || { echo "$1: bar, window and corner show '$got', not '$2 $3 $4'"; exit 1; }
}
usable() { "$ANDROMEDA" outputs --json | jq -c '.[0].usable_area'; }

mkfifo "$ANDROMEDA_RUNTIME_DIR/bar.fifo"
env LAYER_CONTROL=1 "$ANDROMEDA_LAYER_CLIENT" HEADLESS-1 60 \
  < "$ANDROMEDA_RUNTIME_DIR/bar.fifo" > "$ANDROMEDA_RUNTIME_DIR/bar.log" 2>&1 &
exec {bar_fd}> "$ANDROMEDA_RUNTIME_DIR/bar.fifo"
await_lines "$ANDROMEDA_RUNTIME_DIR/bar.log" ready 1
echo "color green FF00FF00" >&"$bar_fd"
await_lines "$ANDROMEDA_RUNTIME_DIR/bar.log" "done green" 1
FILL_COLOR=0xFFFF0000 "$ANDROMEDA_UNMAP_CLIENT" red 1200 640 > /dev/null 2>&1 &
await_window red
area=$(usable)

editor=0
editor_fd=0
open_editor() {
  rm -f "$ANDROMEDA_RUNTIME_DIR/editor.fifo"
  mkfifo "$ANDROMEDA_RUNTIME_DIR/editor.fifo"
  env LAYER_CONTROL=1 LAYER_NAMESPACE=andromeda-widget-edit "$ANDROMEDA_LAYER_CLIENT" HEADLESS-1 0 \
    bottom-layer < "$ANDROMEDA_RUNTIME_DIR/editor.fifo" > "$LOG" 2>&1 &
  editor=$!
  exec {editor_fd}> "$ANDROMEDA_RUNTIME_DIR/editor.fifo"
  await_lines "$LOG" ready 1
  echo "color blue FF0000FF" >&"$editor_fd"
  await_lines "$LOG" "done blue" 1
}
close_editor() {
  kill -"$1" "$editor"
  wait "$editor" 2> /dev/null || true
  exec {editor_fd}>&-
}

shows "before the editor" green red red
open_editor
shows "in the editor" black black blue
[[ $(usable) == "$area" ]] || { echo "the usable area changed under the editor: $area, then $(usable)"; exit 1; }
"$ANDROMEDA" msg overview-open > /dev/null || true
shows "after an ask for the overview" black black blue
"$ANDROMEDA" msg window-close > /dev/null || true
close_editor TERM
shows "after the editor, with the window that a close did not reach" green red red

"$ANDROMEDA" msg overview-open > /dev/null
open_editor
shows "in an editor opened over the overview" black black blue
close_editor TERM
shows "after that editor" green red red

"$ANDROMEDA" msg window-toggle-fullscreen > /dev/null
shows "fullscreen" black red red
open_editor
shows "in the editor over a fullscreen window" black black blue
close_editor KILL
shows "after a killed editor" black red red

"$ANDROMEDA" msg window-toggle-fullscreen > /dev/null
"$ANDROMEDA" msg window-close > /dev/null
widget_log="$ANDROMEDA_RUNTIME_DIR/widget.log"
mkfifo "$ANDROMEDA_RUNTIME_DIR/widget.fifo"
env LAYER_CONTROL=1 LAYER_NAMESPACE=andromeda-desktop-widget-clock-a "$ANDROMEDA_LAYER_CLIENT" HEADLESS-1 0 \
  bottom-layer < "$ANDROMEDA_RUNTIME_DIR/widget.fifo" > "$widget_log" 2>&1 &
exec {widget_fd}> "$ANDROMEDA_RUNTIME_DIR/widget.fifo"
await_lines "$widget_log" ready 1
echo "color red FFFF0000" >&"$widget_fd"
await_lines "$widget_log" "done red" 1
shows "a widget" green black red
env LAYER_CONTROL=1 LAYER_NAMESPACE=later "$ANDROMEDA_LAYER_CLIENT" HEADLESS-1 0 \
  bottom-layer < <(sleep infinity) > "$ANDROMEDA_RUNTIME_DIR/later.log" 2>&1 &
await_lines "$ANDROMEDA_RUNTIME_DIR/later.log" ready 1
shows "a surface over the widget" green black green
open_editor
shows "in the editor over both" black black blue
close_editor TERM
shows "after the editor over both" green black green
