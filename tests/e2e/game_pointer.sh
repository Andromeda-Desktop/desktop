#!/usr/bin/env bash
# A fullscreen game gets the mouse back with the keyboard focus, also when the pointer rests on a second display
# (compositor/src/input/cursor_constraint.cpp, bringPointerToGame). Fails when:
#   - the game has the focus again and asks for the mouse, or never gave it up, and does not get it,
#   - a game without the focus, or a window that is not fullscreen, pulls the pointer over.
# Needs a renderer (GPU or /dev/udmabuf). Logs go to $OUT (default ./artifacts/game-pointer).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/game-pointer}
source "$(dirname "$0")/lib.sh"
CLIENT=$ROOT/compositor/build-debug/tests/seat-log-client
POINTER=$ROOT/compositor/build-debug/tests/pointer-client
boot_headless 2
export XDG_RUNTIME_DIR=$RUNTIME WAYLAND_DISPLAY=wayland-0 ANDROMEDA_SOCKET=$RUNTIME/andromeda-wayland-0.sock
fail() { echo "FAIL: $*"; tail -n 5 "$OUT/game.log" 2> /dev/null; exit 1; }
msg() { "$ANDROMEDA" msg "$@" > /dev/null; }
cat >> "$RUNTIME/andromeda.toml" <<'CONFIG'
[animation]
enabled = false
[output.HEADLESS-1]
position = [0, 0]
[output.HEADLESS-2]
position = [1280, 0]
[[window_rule]]
match.title = "^game$"
default_output = "HEADLESS-1"
[[window_rule]]
match.title = "^chat$"
default_output = "HEADLESS-2"
CONFIG
msg config-reload

mkfifo "$RUNTIME/control"
exec 8<> "$RUNTIME/control"
POINTER_CONSTRAINT_CONTROL=1 "$CLIENT" game <&8 > "$OUT/game.log" 2>&1 &
"$CLIENT" chat > "$OUT/chat.log" 2>&1 &
window() { "$ANDROMEDA" windows --json | jq -r --arg title "$1" '.[] | select(.title == $title) | .id'; }
both() { [[ -n $(window game) && -n $(window chat) ]]; }
poll_for 10 both || fail "the windows did not open"
game=$(window game) chat=$(window chat)
"$ANDROMEDA" settle

count() { grep -c "^$1" "$OUT/game.log" || true; }
more() { (($(count "$1") > $2)); }
# game_does COMMAND: l asks for the mouse, u gives it up.
game_does() {
  local before
  before=$(count "constraint-command $1")
  printf '%s' "$1" >&8
  poll_for 5 more "constraint-command $1" "$before" || fail "the game did not answer to $1"
}
gets_mouse() {
  poll_for 3 more pointer-locked "$2" || fail "$1"
}
keeps_out() {
  sleep 0.5
  (($(count pointer-locked) == $2)) || fail "$1"
}
to_second() { "$POINTER" 2560 720 move 1900 300 pause 100 > /dev/null; }

# A window that is not fullscreen never moves the pointer.
to_second
msg "window-focus:$game"
locks=$(count pointer-locked)
game_does l
keeps_out "a window that is not fullscreen took the pointer from the other display" "$locks"
game_does u

# The action takes the window with the focus on the display under the pointer.
"$POINTER" 2560 720 move 600 300 pause 100 > /dev/null
msg "window-focus:$game"
msg window-toggle-fullscreen
full() { [[ $("$ANDROMEDA" windows --json | jq --arg id "$game" '.[] | select(.id == $id) | .fullscreen') == true ]]; }
poll_for 5 full || fail "the game is not fullscreen"
"$ANDROMEDA" settle

# The game gives the mouse up when it loses the focus, and asks for it when it has the focus back (SDL, Wine).
msg "window-focus:$chat"
to_second
msg "window-focus:$game"
locks=$(count pointer-locked)
game_does l
gets_mouse "the game asked for the mouse after the focus came back, and did not get it" "$locks"

# The game never lets go: the way out is a warp, and the focus alone brings the mouse back.
locks=$(count pointer-locked)
msg "window-focus-warp:$chat"
msg "window-focus:$game"
gets_mouse "the focus came back to a game that still wants the mouse, and it did not get it" "$locks"
game_does u

# Without the focus it gets nothing.
msg "window-focus:$chat"
to_second
locks=$(count pointer-locked)
game_does l
keeps_out "a game without the focus took the pointer from the other display" "$locks"
echo "PASS: $OUT"
