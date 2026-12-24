#!/usr/bin/env bash
# input.accessibility.hover_click: a resting pointer clicks once, the panel's choice, a drag, what stops the count,
# the panel, the ring, and that no button stays down after off, lock or unplug.
# harness: keyboard=none
set -euo pipefail

source "$ANDROMEDA_HARNESS_LIB"

readonly BTN_LEFT=272 BTN_RIGHT=273
readonly OBSERVER="${ANDROMEDA_SEAT_LOG_CLIENT:-./build-debug/tests/seat-log-client}"
readonly DESKTOP=${ANDROMEDA_DESKTOP_CLIENT:-./build-debug/tests/desktop-client}
readonly SAVED=$(dirname "$ANDROMEDA_CONFIG")/settings.toml
readonly LOG="$ANDROMEDA_RUNTIME_DIR/hover-window.log"
readonly SHELL_LOG="$ANDROMEDA_RUNTIME_DIR/hover-shell.log"
readonly SHELL_FIFO="$ANDROMEDA_RUNTIME_DIR/hover-shell-control"
readonly LOCK_LOG="$ANDROMEDA_RUNTIME_DIR/hover-lock.log"
readonly LOCK_FIFO="$ANDROMEDA_RUNTIME_DIR/hover-lock-control"
readonly BEFORE="$ANDROMEDA_RUNTIME_DIR/hover-before.png"
readonly DURING="$ANDROMEDA_RUNTIME_DIR/hover-during.png"
trap 'rm -f "$SAVED"; "$ANDROMEDA" msg config-reload > /dev/null' EXIT

setting() {
  "$DESKTOP" settings-set "input.accessibility.$1" "$2"
  for _ in $(seq 60); do
    [[ $("$DESKTOP" settings-state | sed -n "s/^input\.accessibility\.$1=\([^ ]*\).*/\1/p") == "$2" ]] && return 0
    sleep 0.05
  done
  echo "input.accessibility.$1 never became $2"
  return 1
}
shell() { echo "$1" >&"$shell_fd"; }
# The state line the shell got last.
await_state() {
  local want="hover-click enabled=$1 action=$2 sticky=$3 paused=$4" got=
  for _ in $(seq 60); do
    got=$(grep '^hover-click' "$SHELL_LOG" | tail -n 1) || true
    [[ $got == "$want" ]] && return 0
    sleep 0.05
  done
  echo "$5: the shell heard '$got', expected '$want'"
  exit 1
}
buttons() { grep '^pointer-button' "$1" | sed 's/^pointer-button code=\([0-9]*\) state=\(.\).*/\1\2/' | tr '\n' ' '; }
# Every button the window has seen, as "272p 272r ".
seen=
await_buttons() {
  seen+=$1
  for _ in $(seq 100); do
    [[ $(buttons "$LOG") == "$seen" ]] && return 0
    sleep 0.05
  done
  echo "$2: the window saw '$(buttons "$LOG")', expected '$seen'"
  exit 1
}
# Longer than the delay of 400 ms: nothing may be sent meanwhile.
still_nothing() {
  sleep 0.8 # real time: the click timer runs on the monotonic clock, and nothing marks a click that does not come
  await_buttons "" "$1"
}

LOG_POINTER_INPUT=1 "$OBSERVER" hover-window > "$LOG" 2>&1 &
await_active hover-window
mkfifo "$SHELL_FIFO"
exec {shell_fd}<> "$SHELL_FIFO"
DESKTOP_CLIENT_SHELL_VERSION=14 "$DESKTOP" shell-events <&"$shell_fd" > "$SHELL_LOG" 2>&1 &
await_events "$SHELL_LOG" ready 1 "the shell stand-in"
await_state 0 0 0 0 "on bind"

pointer_hold 1280 720 move 640 360 -- \
  move 600 360 mark rest hold \
  move 604 360 mark wiggle hold \
  move 700 360 mark right hold \
  move 500 360 mark double hold \
  move 400 300 mark press hold \
  move 800 400 mark release hold \
  move 700 300 mark sticky1 hold \
  move 700 400 mark sticky2 hold \
  move 600 200 click "$BTN_LEFT" mark hand hold \
  move 300 300 mark paused hold \
  move 1260 360 mark panel hold \
  move 1260 300 mark paused_panel hold \
  move 300 500 mark paused_window hold \
  move 500 500 mark off_press hold \
  move 600 500 mark lock_press hold \
  move 700 500 mark locked hold \
  move 800 500 mark unplug_press hold

setting hover_click_delay 400
setting hover_click true
await_state 1 0 0 0 "turned on"
still_nothing "turned on under a resting pointer"

pointer_step rest
await_buttons "${BTN_LEFT}p ${BTN_LEFT}r " "a rest"
pointer_step wiggle
still_nothing "a move within the rest radius"

shell "hover-pick 1"
await_state 1 1 0 0 "right chosen"
pointer_step right
await_buttons "${BTN_RIGHT}p ${BTN_RIGHT}r " "a right rest"
await_state 1 0 0 0 "after the right click"

shell "hover-pick 2"
await_state 1 2 0 0 "double chosen"
pointer_step double
await_buttons "${BTN_LEFT}p ${BTN_LEFT}r ${BTN_LEFT}p ${BTN_LEFT}r " "a double rest"

shell "hover-pick 3"
await_state 1 3 0 0 "drag chosen"
pointer_step press
await_buttons "${BTN_LEFT}p " "the first rest of a drag"
still_nothing "a drag whose pointer rests where it pressed"
from=$(wc -l < "$LOG")
pointer_step release
await_buttons "${BTN_LEFT}r " "the second rest of a drag"
if ! tail -n +"$((from + 1))" "$LOG" | awk '/^pointer-motion/ { moved = 1 } /^pointer-button/ { exit !moved }'; then
  echo "the drag let go before the window saw it move"
  exit 1
fi
await_state 1 0 0 0 "after the drag"

shell "hover-pick 1"
shell "hover-pick 1"
await_state 1 1 1 0 "right chosen twice"
pointer_step sticky1
await_buttons "${BTN_RIGHT}p ${BTN_RIGHT}r " "a sticky rest"
pointer_step sticky2
await_buttons "${BTN_RIGHT}p ${BTN_RIGHT}r " "a second sticky rest"
shell "hover-pick 0"
await_state 1 0 0 0 "left chosen"

pointer_step hand
await_buttons "${BTN_LEFT}p ${BTN_LEFT}r " "a click by hand"
still_nothing "a rest after a click by hand"

shell "hover-pick 4"
await_state 1 0 0 1 "paused"
pointer_step paused
still_nothing "a rest while paused"

shell hover-panel
await_events "$SHELL_LOG" hover-panel 1 "the panel"
shell "hover-pick 3"
shell "hover-pick 4"
await_state 1 3 0 1 "drag chosen and paused"
pointer_step panel
await_events "$SHELL_LOG" "panel-button code=$BTN_LEFT state=0" 1 "a rest on the panel while paused"
await_state 1 3 0 1 "a rest on the panel uses no choice"
shell "hover-pick 4"
await_state 1 3 0 0 "resumed"
pointer_step paused_panel
await_events "$SHELL_LOG" "panel-button code=$BTN_LEFT state=0" 2 "a rest on the panel"
await_state 1 3 0 0 "a second rest on the panel"
shell "hover-pick 4"
await_state 1 3 0 1 "paused again"
pointer_step paused_window
still_nothing "a rest off the panel while paused"
shell hover-panel-close
await_state 1 0 0 0 "the panel gone"

# Off lets go of a drag.
shell "hover-pick 3"
pointer_step off_press
await_buttons "${BTN_LEFT}p " "a drag before off"
setting hover_click false
await_buttons "${BTN_LEFT}r " "off under a drag"
await_state 0 0 0 0 "turned off"
setting hover_click true

# Lock lets go of a drag; on the lock screen a rest is a left click whatever was chosen.
shell "hover-pick 3"
pointer_step lock_press
await_buttons "${BTN_LEFT}p " "a drag before the lock"
shell "hover-pick 1"
await_buttons "${BTN_LEFT}r " "another choice under a drag"
shell "hover-pick 3"
await_state 1 3 0 0 "drag chosen before the lock"
mkfifo "$LOCK_FIFO"
exec {lock_fd}<> "$LOCK_FIFO"
LOG_LOCK_INPUT=1 "$ANDROMEDA_LOCK_CLIENT" <&"$lock_fd" > "$LOCK_LOG" 2>&1 &
lock_pid=$!
await_events "$LOCK_LOG" locked 1 "the lock"
await_state 1 0 0 0 "locked"
pointer_step locked
await_events "$LOCK_LOG" "pointer-button code=$BTN_LEFT state=released" 1 "a rest on the lock screen"
if [[ $(buttons "$LOCK_LOG") != "${BTN_LEFT}p ${BTN_LEFT}r " ]]; then
  echo "the lock screen saw '$(buttons "$LOCK_LOG")'"
  exit 1
fi
echo unlock >&"$lock_fd"
wait "$lock_pid"
await_active hover-window
await_buttons "" "unlocking"

# The lock takes a running drag's button away, and unplugging the pointer does too.
shell "hover-pick 3"
pointer_step unplug_press
await_buttons "${BTN_LEFT}p " "a drag before the unplug"
kill "$POINTER_HOLD_PID"
wait "$POINTER_HOLD_PID" 2> /dev/null || true
exec {POINTER_HOLD_FD}>&-
await_buttons "${BTN_LEFT}r " "unplugged under a drag"

# The ring: nothing before a rest, the accent while it counts, gone after the click.
shell "hover-pick 0"
"$DESKTOP" settings-set appearance.accent "#ff0000ff"
setting hover_click_delay 3000
ring_red() { "$ANDROMEDA_PIXEL_PROBE" "$1" count 'r > 0.8 && g < 0.2 && b < 0.2' 48x48+616+336; }
pointer_hold 1280 720 move 100 100 -- move 640 360 mark ring hold
"$ANDROMEDA" settle
grim "$BEFORE"
if (($(ring_red "$BEFORE") != 0)); then
  echo "red in the ring's place before any rest"
  exit 1
fi
pointer_step ring
red=0
for _ in $(seq 100); do
  grim "$DURING"
  red=$(ring_red "$DURING")
  ((red > 40)) && break
  sleep 0.05
done
if ((red <= 40)); then
  echo "no accent ring around a resting pointer ($red red pixels)"
  exit 1
fi
await_buttons "${BTN_LEFT}p ${BTN_LEFT}r " "a rest with a ring"
for _ in $(seq 60); do
  grim "$DURING"
  (($(ring_red "$DURING") == 0)) && break
  sleep 0.05
done
if (($(ring_red "$DURING") != 0)); then
  echo "the ring stayed after its click"
  exit 1
fi
pointer_release
echo "a resting pointer clicks once, drags, stops for the hand and the pause, and leaves no button down"
