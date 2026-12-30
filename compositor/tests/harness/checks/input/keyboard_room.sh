#!/usr/bin/env bash
# dsk_shell_v1 set_on_screen_keyboard_room: a tiled, a maximized and a snapped window give up what the on-screen
# keyboard covers of them, on whichever side of it is larger. They follow when it is named again, not while it moves.
# In the middle of the screen it floats over them, and a window whose text cursor it covers moves out from under it.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly OBSERVER="${ANDROMEDA_SEAT_LOG_CLIENT:-./build-debug/tests/seat-log-client}"
readonly DESKTOP="${ANDROMEDA_DESKTOP_CLIENT:-./build-debug/tests/desktop-client}"
readonly SHELL_LOG="$ANDROMEDA_RUNTIME_DIR/room-shell.log"
readonly SHELL_FIFO="$ANDROMEDA_RUNTIME_DIR/room-shell-requests"
# The space windows keep from the case.
readonly CLEAR=8

cat >> "$ANDROMEDA_CONFIG" <<'CONF'

[animation]
enabled = false

[[window_rule]]
match.title = "^room-(free|snapped|full)$"
default_floating = true
default_floating_size_px = { width = 300, height = 200 }
default_position = { x = 500, y = 480, anchor = "top_left" }
CONF
"$ANDROMEDA" msg config-reload > /dev/null

open_window() {
  local name=$1
  shift
  env "$@" SEAT_LOG_APP_ID="$name" LOG_POINTER_INPUT=1 "$OBSERVER" "$name" > "$ANDROMEDA_RUNTIME_DIR/$name.log" 2>&1 &
  await_active "$name"
}
# edges NAME: its left, top, right and bottom.
edges() {
  "$ANDROMEDA" windows --json | jq -r --arg t "$1" '.[] | select(.title == $t) | "\(.x) \(.y) \(.x + .w) \(.y + .h)"'
}
shell() { echo "$1" >&"$requests"; }
marks=0
synced() {
  marks=$((marks + 1))
  shell "mark $marks"
  await_lines "$SHELL_LOG" "mark $marks\$" 1
  "$ANDROMEDA" settle > /dev/null
}
# clear_of NAME SIDE LINE: the window ends (above, left) or starts (below, right) within a gap of LINE.
clear_of() {
  local left top right bottom off
  for _ in $(seq 40); do
    read -r left top right bottom < <(edges "$1")
    case $2 in
      above) off=$(($3 - bottom)) ;;
      below) off=$((top - $3)) ;;
      left) off=$(($3 - right)) ;;
      right) off=$((left - $3)) ;;
    esac
    ((off >= 0 && off <= 24)) && return 0
    sleep 0.05
  done
  echo "$4: '$1' is at $left,$top to $right,$bottom, which is not $2 $3"
  exit 1
}
same_place() {
  for _ in $(seq 40); do
    [[ $(edges "$1") == "$2" ]] && return 0
    sleep 0.05
  done
  echo "$3: '$1' is at $(edges "$1"), expected $2"
  exit 1
}

open_window room-tiled
"$ANDROMEDA" msg window-toggle-maximize > /dev/null
open_window room-snapped
"$ANDROMEDA" msg window-snap:left > /dev/null
open_window room-full
"$ANDROMEDA" msg window-toggle-maximize > /dev/null
open_window room-free
"$ANDROMEDA" settle > /dev/null
tiled=$(edges room-tiled)
snapped=$(edges room-snapped)
full=$(edges room-full)
free=$(edges room-free)

mkfifo "$SHELL_FIFO"
exec {requests}<> "$SHELL_FIFO"
DESKTOP_CLIENT_SHELL_VERSION=21 "$DESKTOP" shell-events <&"$requests" > "$SHELL_LOG" 2>&1 &
shell_pid=$!
await_events "$SHELL_LOG" ready 1 "the shell stand-in"
shell "keyboard-room 1"

# 700 x 240 at the bottom, a gap from the edge.
shell "keyboard-float 290 472 700 240"
synced
for name in room-tiled room-full room-snapped; do
  clear_of "$name" above $((472 - CLEAR)) "at the bottom"
done
same_place room-free "$free" "at the bottom"

# It moves to the top: nothing follows until it rests.
low=$(edges room-full)
shell "keyboard-move 290 8"
synced
same_place room-full "$low" "on its way"
shell "keyboard-rest"
synced
for name in room-tiled room-full room-snapped; do
  clear_of "$name" below $((248 + CLEAR)) "at the top"
done

# The middle: too little is left on any side.
shell "keyboard-move 290 240"
shell "keyboard-rest"
synced
same_place room-full "$full" "in the middle"
same_place room-tiled "$tiled" "in the middle"

# Under the right half alone, the left one is whole.
shell "keyboard-move 660 472"
shell "keyboard-rest"
synced
same_place room-snapped "$snapped" "beside the snapped window"
clear_of room-full above $((472 - CLEAR)) "beside the snapped window"

shell "keyboard-close"
synced
same_place room-full "$full" "gone"
same_place room-tiled "$tiled" "gone"

# A tall, narrow one at the right edge leaves the left of the screen.
shell "keyboard-float 972 200 300 300"
synced
clear_of room-full left $((972 - CLEAR)) "at the right edge"
same_place room-snapped "$snapped" "at the right edge"

# The shell goes, and the room with it.
kill "$shell_pid"
wait "$shell_pid" || true
same_place room-full "$full" "without a shell"
echo "windows make room around the keyboard where it rests"
