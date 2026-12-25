#!/usr/bin/env bash
# dsk_shell_v1 set_on_screen_keyboard: a floating and a fullscreen window rise by what their text cursor needs to stay
# above the keyboard's case, and come back when it unmaps, when they lose the focus and when the shell dies. A cursor
# beside the case lifts nothing.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly OBSERVER="${ANDROMEDA_SEAT_LOG_CLIENT:-./build-debug/tests/seat-log-client}"
readonly DESKTOP="${ANDROMEDA_DESKTOP_CLIENT:-./build-debug/tests/desktop-client}"
readonly SHELL_LOG="$ANDROMEDA_RUNTIME_DIR/lift-shell.log"
readonly SHELL_FIFO="$ANDROMEDA_RUNTIME_DIR/lift-shell-requests"
# The keyboard covers 300 of the 720 high screen, so it starts at 420, and a cursor ends 24 above that.
readonly COVERED=300 TOP=420 GAP=24
readonly PROBE_Y=300

cat >> "$ANDROMEDA_CONFIG" <<'CONF'

[animation]
enabled = false

[[window_rule]]
match.title = "^lift-field$"
default_floating = true
default_floating_size_px = { width = 400, height = 500 }
default_position = { x = 200, y = 200, anchor = "top_left" }
CONF
"$ANDROMEDA" msg config-reload > /dev/null

window_log() { echo "$ANDROMEDA_RUNTIME_DIR/$1.log"; }
# open_window NAME [VAR=VALUE...]: a window that takes the focus.
open_window() {
  local name=$1
  shift
  env "$@" SEAT_LOG_APP_ID="$name" LOG_POINTER_INPUT=1 "$OBSERVER" "$name" > "$(window_log "$name")" 2>&1 &
  await_active "$name"
}
field() { "$ANDROMEDA" windows --json | jq -r --arg t "$1" ".[] | select(.title == \$t) | .$2"; }
marks=0
shell() { echo "$1" >&"$requests"; }
synced() {
  marks=$((marks + 1))
  shell "mark $marks"
  await_lines "$SHELL_LOG" "mark $marks\$" 1
}
opens=0
keyboard_open() {
  opens=$((opens + 1))
  shell "keyboard-open $COVERED${1:+ $1}"
  await_lines "$SHELL_LOG" 'keyboard-open$' "$opens"
}
keyboard_close() {
  shell keyboard-close
  synced
}
# probe NAME X Y: the height inside window NAME that lies at a point of the screen. Both moves end at the same height.
probe() {
  local log before
  log=$(window_log "$1")
  "$ANDROMEDA" settle > /dev/null
  before=$(events "$log" pointer-motion)
  "$ANDROMEDA_POINTER_CLIENT" 1280 720 move $(($2 + 5)) "$3" move "$2" "$3" > /dev/null
  await_lines "$log" pointer-motion $((before + 1)) || return 1
  grep '^pointer-motion' "$log" | tail -n 1 | sed 's/.* y=//; s/\..*//'
}
# expect_at NAME X Y HEIGHT LABEL: HEIGHT of window NAME lies at the point.
expect_at() {
  local got=
  got=$(probe "$1" "$2" "$3") || { echo "$5: window '$1' is not under $2,$3"; exit 1; }
  if ((got < $4 - 1 || got > $4 + 1)); then
    echo "$5: height $got of '$1' lies at $2,$3, expected $4"
    exit 1
  fi
}

mkfifo "$SHELL_FIFO"
exec {requests}<> "$SHELL_FIFO"
DESKTOP_CLIENT_SHELL_VERSION=17 "$DESKTOP" shell-events <&"$requests" > "$SHELL_LOG" 2>&1 &
shell_pid=$!
await_events "$SHELL_LOG" ready 1 "the shell stand-in"
# As the shell does while its keyboard is open.
shell "follow-text-input 1"

open_window lift-other
open_window lift-field ENABLE_TEXT_INPUT=1 TEXT_INPUT_CURSOR_RECT=40,450,2,18
"$ANDROMEDA" settle > /dev/null
box=$("$ANDROMEDA" windows --json | jq -c '.[] | select(.title == "lift-field") | [.x, .y, .w, .h]')
probe_x=$(($(field lift-field x) + 100))
height=$(probe lift-field "$probe_x" "$PROBE_Y")
# The cursor rectangle ends 468 below the window's surface.
lift=$((PROBE_Y - height + 468 + GAP - TOP))
if ((lift <= 0 || lift >= COVERED)); then
  echo "the window does not lie where this check expects it: a lift of $lift"
  exit 1
fi
lifted=$((height + lift))

keyboard_open
expect_at lift-field "$probe_x" "$PROBE_Y" "$lifted" "the floating window did not rise"
if [[ $("$ANDROMEDA" windows --json | jq -c '.[] | select(.title == "lift-field") | [.x, .y, .w, .h]') != "$box" ]]; then
  echo "the lift changed the window's box from $box"
  exit 1
fi
keyboard_close
expect_at lift-field "$probe_x" "$PROBE_Y" "$height" "the window did not come back when the keyboard unmapped"

keyboard_open early
expect_at lift-field "$probe_x" "$PROBE_Y" "$lifted" "a keyboard named before its first commit lifted nothing"
"$ANDROMEDA" msg "window-focus:$(field lift-other id)" > /dev/null
await_active lift-other
expect_at lift-field "$probe_x" "$PROBE_Y" "$height" "the window did not come back when it lost the focus"
"$ANDROMEDA" msg "window-focus:$(field lift-field id)" > /dev/null
await_active lift-field
expect_at lift-field "$probe_x" "$PROBE_Y" "$lifted" "the window did not rise when it took the focus again"
keyboard_close

# The cursor lies at x 240; this case starts at 700.
keyboard_open "700 500"
expect_at lift-field "$probe_x" "$PROBE_Y" "$height" "a cursor beside the case lifted the window"
keyboard_close

# A field low on the screen: fullscreen puts its cursor under the keyboard.
open_window lift-full ENABLE_TEXT_INPUT=1 TEXT_INPUT_CURSOR_RECT=40,600,2,18
"$ANDROMEDA" msg window-toggle-fullscreen > /dev/null
"$ANDROMEDA" settle > /dev/null
expect_at lift-full 100 "$PROBE_Y" "$PROBE_Y" "the fullscreen window does not cover the screen"
keyboard_open
expect_at lift-full 100 "$PROBE_Y" $((PROBE_Y + 618 + GAP - TOP)) "the fullscreen window did not rise"
keyboard_close
expect_at lift-full 100 "$PROBE_Y" "$PROBE_Y" "the fullscreen window did not come back"

keyboard_open
expect_at lift-full 100 "$PROBE_Y" $((PROBE_Y + 618 + GAP - TOP)) "the fullscreen window did not rise again"
kill "$shell_pid"
wait "$shell_pid" || true
expect_at lift-full 100 "$PROBE_Y" "$PROBE_Y" "a shell that died left the window lifted"
echo "the focused window rises for the on-screen keyboard and comes back"
