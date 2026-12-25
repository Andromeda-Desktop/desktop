#!/usr/bin/env bash
# dsk_shell_v1.get_area_scroller: only the session shell gets one. Its steps reach the window under the point as wheel
# notches; the client gets enter and leave of its own while the user's pointer stays on another client, and never two
# enters at once. The window closing, a lock and a second scroller send gone.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly POINTER="${ANDROMEDA_POINTER_CLIENT:-./build-debug/tests/pointer-client}"
readonly OBSERVER="${ANDROMEDA_SEAT_LOG_CLIENT:-./build-debug/tests/seat-log-client}"
readonly SHELL_CLIENT="${ANDROMEDA_DESKTOP_CLIENT:-./build-debug/tests/desktop-client}"
readonly POPUP_CLIENT="${ANDROMEDA_POPUP_CLIENT:-./build-debug/tests/popup-client}"
# The harness trusts binaries in its runtime directory, and a trusted andromeda-shell is the session shell.
readonly SESSION_SHELL="$ANDROMEDA_RUNTIME_DIR/area-shell/andromeda-shell"
readonly PAGE_LOG="$ANDROMEDA_RUNTIME_DIR/area-page.log"
readonly OTHER_LOG="$ANDROMEDA_RUNTIME_DIR/area-other.log"
readonly SHELL_LOG="$ANDROMEDA_RUNTIME_DIR/area-shell.log"
readonly STRANGER_LOG="$ANDROMEDA_RUNTIME_DIR/area-stranger.log"
readonly POPUP_LOG="$ANDROMEDA_RUNTIME_DIR/area-popup.log"
readonly POPUP_WIRE="$ANDROMEDA_RUNTIME_DIR/area-popup.wire"
readonly LOCK_LOG="$ANDROMEDA_RUNTIME_DIR/area-lock.log"

mkdir -p "${SESSION_SHELL%/*}"
cp "$SHELL_CLIENT" "$SESSION_SHELL"
pids=()
trap 'kill "${pids[@]}" 2> /dev/null || true' EXIT

cat >> "$ANDROMEDA_CONFIG" <<'CONF'

[animation]
enabled = false
CONF
"$ANDROMEDA" msg config-reload > /dev/null

mkfifo "$ANDROMEDA_RUNTIME_DIR"/area-{shell,stranger,popup,lock}.fifo
exec {shell_fd}<> "$ANDROMEDA_RUNTIME_DIR/area-shell.fifo"
exec {stranger_fd}<> "$ANDROMEDA_RUNTIME_DIR/area-stranger.fifo"
exec {popup_fd}<> "$ANDROMEDA_RUNTIME_DIR/area-popup.fifo"
exec {lock_fd}<> "$ANDROMEDA_RUNTIME_DIR/area-lock.fifo"

DESKTOP_CLIENT_SHELL_VERSION=19 "$SESSION_SHELL" shell-events <&"$shell_fd" > "$SHELL_LOG" 2>&1 &
pids+=($!)
DESKTOP_CLIENT_SHELL_VERSION=19 "$SHELL_CLIENT" shell-events <&"$stranger_fd" > "$STRANGER_LOG" 2>&1 &
pids+=($!)
await_events "$SHELL_LOG" ready 1 "the session shell"
await_events "$STRANGER_LOG" ready 1 "another client"

marks=0
# Sends the lines to the session shell and returns once the compositor handled them.
shell() {
  marks=$((marks + 1))
  printf '%s\n' "$@" "mark $marks" >&"$shell_fd"
  await_lines "$SHELL_LOG" "mark $marks\$" 1
}

gone=0
expect_gone() {
  gone=$((gone + 1))
  await_events "$SHELL_LOG" scroller-gone "$gone" "$1"
}

# A point with no window has nothing to scroll.
shell "scroller 640 360"
expect_gone "a scroller on an empty screen"
shell "scroller-destroy"

LOG_POINTER_INPUT=1 "$OBSERVER" area-page > "$PAGE_LOG" 2>&1 &
page_pid=$!
pids+=("$page_pid")
await_until "$AWAIT_TRIES" "$AWAIT_STEP" window_by_title area-page > /dev/null
LOG_POINTER_INPUT=1 "$OBSERVER" area-other > "$OTHER_LOG" 2>&1 &
pids+=($!)
await_until "$AWAIT_TRIES" "$AWAIT_STEP" window_by_title area-other > /dev/null
"$ANDROMEDA" settle > /dev/null

centre() { window_by_title "$1" | jq -r '"\(.x + (.w / 2 | floor)) \(.y + (.h / 2 | floor))"'; }
read -r page_x page_y < <(centre area-page)
read -r other_x other_y < <(centre area-other)
move() { "$POINTER" 1280 720 move "$1" "$2" > /dev/null; }

# The enters, leaves and wheel notches a window got since `seen`.
pointer_log() { tail -n +$((seen + 1)) "$1" | grep -E '^pointer-(enter|leave|axis)' | tr '\n' ' ' || true; }
forget() { seen=$(wc -l < "$PAGE_LOG"); }
expect_page() {
  local want=$1 label=$2 got
  for _ in $(seq 60); do
    got=$(pointer_log "$PAGE_LOG")
    [[ $got == "$want" ]] && return 0
    sleep 0.1
  done
  echo "$label: the window got [$got], not [$want]"
  exit 1
}
readonly ENTER='pointer-enter ' LEAVE='pointer-leave '
down() { printf 'pointer-axis axis=0 value=%s.000 ' "$1"; }

move "$other_x" "$other_y"
await_events "$OTHER_LOG" pointer-enter 1 "the user's pointer on the other window"
"$ANDROMEDA" settle > /dev/null
forget
other_seen=$(wc -l < "$OTHER_LOG")
other_unchanged() {
  if tail -n +$((other_seen + 1)) "$OTHER_LOG" | grep -qE '^pointer-(enter|leave|axis)'; then
    echo "$1: the window under the user's pointer got $(tail -n +$((other_seen + 1)) "$OTHER_LOG" | tr '\n' '|')"
    exit 1
  fi
}

# Another client's scroller does nothing: the first events the window gets are those of the session shell's.
printf 'scroller %s %s\nscroll 3\nmark stranger\n' "$page_x" "$page_y" >&"$stranger_fd"
await_events "$STRANGER_LOG" "mark stranger" 1 "another client's requests"
shell "scroller $page_x $page_y" "scroll 1" "scroll -2" "scroll 0"
expect_page "$ENTER$(down 15)$(down -30)" "the session shell's steps"
if [[ $(events "$STRANGER_LOG" scroller-gone) != 0 ]]; then
  echo "another client's object is not inert: it got gone"
  exit 1
fi
other_unchanged "while the steps run"
shell "scroller-destroy"
expect_page "$ENTER$(down 15)$(down -30)$LEAVE" "the destroyed scroller"
other_unchanged "after the scroller is destroyed"

# The user's pointer is on the window: the steps alone.
move "$page_x" "$page_y"
expect_page "$ENTER$(down 15)$(down -30)$LEAVE$ENTER" "the user's pointer on the window"
forget
shell "scroller $page_x $page_y" "scroll 1" "scroller-destroy"
expect_page "$(down 15)" "steps to the window under the user's pointer"
move "$other_x" "$other_y"
expect_page "$(down 15)$LEAVE" "the user's own leave is the only one"

# The user's pointer enters the window between two steps: the scroller's enter ends first.
forget
shell "scroller $page_x $page_y" "scroll 1"
expect_page "$ENTER$(down 15)" "a step before the user's pointer arrives"
move "$page_x" "$page_y"
expect_page "$ENTER$(down 15)$LEAVE$ENTER" "the user's pointer arriving during the steps"
shell "scroll 1" "scroller-destroy"
move "$other_x" "$other_y"
expect_page "$ENTER$(down 15)$LEAVE$ENTER$(down 15)$LEAVE" "the steps after the user's pointer arrived"

# A second scroller ends the first; the window closing ends the second.
shell "scroller $page_x $page_y" "scroll 1"
shell "scroller $page_x $page_y"
expect_gone "the scroller a newer one replaced"
forget
shell "scroll 1"
kill "$page_pid"
wait "$page_pid" || true
expect_gone "the window closed"
shell "scroll 1" "scroller-destroy"

# Another surface of the same client under the user's pointer: it is left, and entered again at the end.
WAYLAND_DEBUG=client "$POPUP_CLIENT" --popup-on-stdin <&"$popup_fd" > "$POPUP_LOG" 2> "$POPUP_WIRE" &
pids+=($!)
await_lines "$POPUP_LOG" 'ready$' 1
await_until "$AWAIT_TRIES" "$AWAIT_STEP" window_by_title popup-focus-regression > /dev/null
echo >&"$popup_fd"
await_lines "$POPUP_LOG" 'popup-mapped$' 1
"$ANDROMEDA" settle > /dev/null
read -r window_x window_y < <(window_by_title popup-focus-regression | jq -r '"\(.x) \(.y)"')
read -r point_x point_y < <(centre popup-focus-regression)
move $((window_x + 80)) $((window_y + 60))
"$ANDROMEDA" settle > /dev/null
# "enter:wl_surface#N leave:wl_surface#N axis ..." since the wire log's line `wire_seen`.
wire() {
  tail -n +$((wire_seen + 1)) "$POPUP_WIRE" \
    | sed -nE 's/.*wl_pointer[#@][0-9]+\.(enter|leave)\([0-9]+, wl_surface[#@]([0-9]+).*/\1:\2/p;
               s/.*wl_pointer[#@][0-9]+\.(axis)\(.*/\1/p' | tr '\n' ' '
}
wire_seen=0
popup_surface=$(wire | grep -oE 'enter:[0-9]+' | tail -1 | cut -d: -f2)
wire_seen=$(wc -l < "$POPUP_WIRE")
shell "scroller $point_x $point_y" "scroll 1"
await_lines "$POPUP_WIRE" '.*wl_pointer[#@][0-9]*\.axis(' 1
main_surface=$(wire | grep -oE 'enter:[0-9]+' | head -1 | cut -d: -f2)
if [[ -z $popup_surface || -z $main_surface || $popup_surface == "$main_surface" ]]; then
  echo "the popup and its window are not two entered surfaces: '$popup_surface' '$main_surface': $(wire)"
  exit 1
fi
shell "scroller-destroy"
want="leave:$popup_surface enter:$main_surface axis leave:$main_surface enter:$popup_surface "
for _ in $(seq 60); do
  [[ $(wire) == "$want" ]] && break
  sleep 0.1
done
if [[ $(wire) != "$want" ]]; then
  echo "another surface of the same client: got [$(wire)], not [$want]"
  exit 1
fi

# A lock ends the scrolling: the window is left.
move 1 1
"$ANDROMEDA" settle > /dev/null
wire_seen=$(wc -l < "$POPUP_WIRE")
shell "scroller $point_x $point_y" "scroll 1"
"$ANDROMEDA_LOCK_CLIENT" <&"$lock_fd" > "$LOCK_LOG" 2>&1 &
pids+=($!)
await_lines "$LOCK_LOG" locked 1
expect_gone "the screen locked"
for _ in $(seq 60); do
  [[ $(wire) == *"axis leave:$main_surface "* ]] && break
  sleep 0.1
done
if [[ $(wire) != *"axis leave:$main_surface "* ]]; then
  echo "the window was not left at the lock: $(wire)"
  exit 1
fi
shell "scroller-destroy" "scroller $point_x $point_y"
expect_gone "a scroller on a locked screen"
echo "the area scroller reached only the window under its point, for the session shell only"
