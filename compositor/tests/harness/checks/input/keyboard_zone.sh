#!/usr/bin/env bash
# The named on-screen keyboard's exclusive zone makes room through tiled windows only: a low floating window and a
# snapped one keep their boxes while it shows and after it hides, and a window that opens floating meanwhile starts
# above it.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly OBSERVER="${ANDROMEDA_SEAT_LOG_CLIENT:-./build-debug/tests/seat-log-client}"
readonly DESKTOP="${ANDROMEDA_DESKTOP_CLIENT:-./build-debug/tests/desktop-client}"
readonly SHELL_LOG="$ANDROMEDA_RUNTIME_DIR/zone-shell.log"
readonly SHELL_FIFO="$ANDROMEDA_RUNTIME_DIR/zone-shell-requests"
# The keyboard covers 300 of the 720 high screen.
readonly COVERED=300 ABOVE=420

cat >> "$ANDROMEDA_CONFIG" <<'CONF'

[animation]
enabled = false

[[window_rule]]
match.title = "^room-low$"
default_floating = true
default_floating_size_px = { width = 300, height = 180 }
default_position = { x = 700, y = 520, anchor = "top_left" }

[[window_rule]]
match.title = "^room-snapped$"
default_floating = true
default_floating_size_px = { width = 300, height = 200 }
default_position = { x = 100, y = 100, anchor = "top_left" }

[[window_rule]]
match.title = "^room-new$"
default_floating = true
default_floating_size_px = { width = 300, height = 180 }
default_position = { x = 400, y = 520, anchor = "top_left" }
CONF
"$ANDROMEDA" msg config-reload > /dev/null

open_window() {
  "$OBSERVER" "$1" > "$ANDROMEDA_RUNTIME_DIR/$1.log" 2>&1 &
  await_active "$1"
}
box() { "$ANDROMEDA" windows --json | jq -r --arg t "$1" '.[] | select(.title == $t) | "\(.w)x\(.h)+\(.x)+\(.y)"'; }
bottom() { "$ANDROMEDA" windows --json | jq -r --arg t "$1" '.[] | select(.title == $t) | .y + .h'; }
usable() { "$ANDROMEDA" outputs --json | jq -r '.[0].usable_area.height'; }
await_usable() {
  local got=
  for _ in $(seq 100); do
    got=$(usable)
    [[ $got == "$1" ]] && break
    sleep 0.05
  done
  if [[ $got != "$1" ]]; then
    echo "$2: the usable area is $got high, expected $1"
    exit 1
  fi
  "$ANDROMEDA" settle > /dev/null
}
# unmoved LABEL: both floats have the boxes they had before.
unmoved() {
  if [[ $(box room-low) != "$low" || $(box room-snapped) != "$snapped" ]]; then
    echo "$1: the low window is $(box room-low) (was $low), the snapped one $(box room-snapped) (was $snapped)"
    exit 1
  fi
}
made_room() {
  if (($(bottom room-tiled) > ABOVE)); then
    echo "$1: the tiled window made no room: $(box room-tiled)"
    exit 1
  fi
}

open_window room-tiled
open_window room-low
open_window room-snapped
"$ANDROMEDA" msg window-snap:left > /dev/null
"$ANDROMEDA" settle > /dev/null
low=$(box room-low)
snapped=$(box room-snapped)

mkfifo "$SHELL_FIFO"
exec {requests}<> "$SHELL_FIFO"
DESKTOP_CLIENT_SHELL_VERSION=17 "$DESKTOP" shell-events <&"$requests" > "$SHELL_LOG" 2>&1 &
await_events "$SHELL_LOG" ready 1 "the shell stand-in"

echo "keyboard-open $COVERED" >&"$requests"
await_usable "$ABOVE" "the keyboard"
unmoved "shown"
made_room "shown"

open_window room-new
"$ANDROMEDA" settle > /dev/null
if (($(bottom room-new) > ABOVE)); then
  echo "a window that opened while the keyboard showed lies under it: $(box room-new)"
  exit 1
fi

echo "keyboard-close" >&"$requests"
await_usable 720 "the keyboard gone"
unmoved "hidden"

echo "keyboard-open $COVERED early" >&"$requests"
await_usable "$ABOVE" "a keyboard named before its first commit"
unmoved "named early"
made_room "named early"
echo "keyboard-close" >&"$requests"
await_usable 720 "the keyboard gone again"
unmoved "hidden again"
echo "the keyboard's zone moves no floating window"
