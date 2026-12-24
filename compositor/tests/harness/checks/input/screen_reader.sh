#!/usr/bin/env bash
# input.accessibility.screen_reader: turning it on starts `orca` with the keyboard service on the session bus; only
# that process may call it. A watched key reaches it and the app, a grabbed one no app, and a locked session tells it
# nothing and takes nothing. Super+Alt+S turns it off with every key grabbed, and the process and the bus name go.
# Without `orca` the setting turns itself off and the shell is told why. Runs one instance on a private session bus,
# with a stand-in as the only program in its PATH.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"
source "$ANDROMEDA_REPO/../tests/headless.sh"

readonly DESKTOP=${ANDROMEDA_DESKTOP_CLIENT:-./build-debug/tests/desktop-client}
readonly OBSERVER=${ANDROMEDA_SEAT_LOG_CLIENT:-./build-debug/tests/seat-log-client}
readonly LOCK_CLIENT=${ANDROMEDA_LOCK_CLIENT:-./build-debug/tests/lock-client}
readonly STAND_IN=$ANDROMEDA_REPO/tests/harness/clients/screen_reader_stand_in.py
readonly NAME=org.freedesktop.a11y.Manager
readonly KEY_A=30 KEY_S=31 KEY_H=35 KEY_LEFTSHIFT=42 KEY_M=50 KEY_LEFTALT=56 KEY_CAPSLOCK=58 KEY_LEFTMETA=125
# As X keycodes, which KeyEvent carries.
readonly X_A=38 X_M=58

RT=$(mktemp -d /tmp/srd.XXXXXXXX)
PIDS=()
cleanup() {
  local pid
  for pid in "${PIDS[@]}"; do kill "$pid" 2> /dev/null || true; done
  for pid in "${PIDS[@]}"; do wait "$pid" 2> /dev/null || true; done
  rm -rf "$RT"
}
trap cleanup EXIT

readonly APP_LOG=$RT/app.log SHELL_LOG=$RT/shell.log LOCK_LOG=$RT/lock.log READER_LOG=$RT/reader.log
fail() {
  echo "$*"
  for log in "$READER_LOG" "$APP_LOG"; do
    [[ -f $log ]] && tail -n 20 "$log" | sed "s/^/  ${log##*/} | /"
  done
  grep -iE 'screen.reader|a11y' "$RT/compositor.log" | tail -n 20 | sed 's/^/  compositor | /' || true
  exit 1
}

dbus-daemon --session --nofork --print-address=3 3> "$RT/bus-address" &
PIDS+=($!)
await_lines "$RT/bus-address" unix: 1
BUS=$(head -n 1 "$RT/bus-address")

mkdir "$RT/bin"
ln -s "$STAND_IN" "$RT/bin/orca"
mkfifo "$RT/reader-control" "$RT/lock-control"
exec {reader_fd}<> "$RT/reader-control"
exec {lock_fd}<> "$RT/lock-control"
printf '[general]\nxwayland = false\nautostart = []\n' > "$RT/config.toml"

headless_compositor "$RT" 1 "$RT/config.toml" -uDBUS_SESSION_BUS_ADDRESS \
  DBUS_SESSION_BUS_ADDRESS="$BUS" \
  DBUS_SYSTEM_BUS_ADDRESS="unix:path=$RT/no-system-bus" \
  XDG_DATA_HOME="$RT/xdg-data" \
  SCREEN_READER_LOG="$READER_LOG" \
  SCREEN_READER_CONTROL="$RT/reader-control" \
  PATH="$RT/bin" \
  > "$RT/compositor.log" 2>&1 &
PIDS+=($!)
wait_compositor "${PIDS[-1]}" "$RT/andromeda-wayland-0.sock" || fail "the compositor did not start"
export XDG_RUNTIME_DIR=$RT WAYLAND_DISPLAY=wayland-0 ANDROMEDA_SOCKET=$RT/andromeda-wayland-0.sock \
  ANDROMEDA_RUNTIME_DIR=$RT ANDROMEDA_CONFIG=$RT/config.toml ANDROMEDA_LOG=$RT/compositor.log

key() { "$ANDROMEDA" seat-key-test "$1" "$2" > /dev/null; }
reader() {
  local answered
  answered=$(events "$READER_LOG" "done $1")
  echo "$*" >&"$reader_fd"
  await_lines "$READER_LOG" "done $1" $((answered + 1)) || fail "the reader's '$*' was not answered"
}
setting() { "$DESKTOP" settings-state | sed -n 's/^input\.accessibility\.screen_reader=\([^ ]*\).*/\1/p'; }
setting_is() { [[ $(setting) == "$1" ]]; }
await_setting() { await_until 200 0.05 setting_is "$1" || fail "screen_reader never became $1: $(setting)"; }
name_owned() {
  busctl --address="$BUS" call org.freedesktop.DBus /org/freedesktop/DBus org.freedesktop.DBus NameHasOwner s "$NAME"
}
name_is() { [[ $(name_owned) == "b $1" ]]; }
# Taps a key and returns once the app saw it, after all that was sent to the app before.
app_tap() {
  local seen
  seen=$(events "$APP_LOG" "keyboard-key code=$1 state=released")
  key tap "$1"
  await_lines "$APP_LOG" "keyboard-key code=$1 state=released" $((seen + 1)) || fail "key $1 never reached the app"
}
app_saw() { events "$APP_LOG" "keyboard-key code=$1 "; }

# The seat gets its keyboard with the first key; the windows bind it from then on.
key tap "$KEY_LEFTSHIFT"
"$DESKTOP" shell-events > "$SHELL_LOG" 2>&1 &
PIDS+=($!)
await_events "$SHELL_LOG" ready 1 "the shell stand-in"
"$OBSERVER" reader-window > "$APP_LOG" 2>&1 &
PIDS+=($!)
await_active reader-window
name_is false || fail "the keyboard service is on the bus with the reader off: $(name_owned)"

"$DESKTOP" settings-set input.accessibility.screen_reader true
await_lines "$READER_LOG" "started pid=[0-9]* args=--replace" 1 || fail "orca did not start"
reader_pid=$(sed -n 's/^started pid=\([0-9]*\) .*/\1/p' "$READER_LOG")
name_is true || fail "no keyboard service on the bus with the reader on"

reader watch
app_tap "$KEY_A"
await_lines "$READER_LOG" "key released=1 keysym=0x61 keycode=$X_A" 1 || fail "a watched key was not reported"
events_a=$(events "$READER_LOG" "key released=0 keysym=0x61 ")
((events_a == 1)) || fail "one press of A was reported $events_a times"

# Caps Lock as the reader's modifier, and H as a shortcut of its own.
reader grabs 0xffe5 0x68 0
key tap "$KEY_H"
key press "$KEY_CAPSLOCK"
key tap "$KEY_A"
key release "$KEY_CAPSLOCK"
app_tap "$KEY_M"
(($(app_saw "$KEY_H") == 0)) || fail "a grabbed shortcut reached the app"
(($(app_saw "$KEY_CAPSLOCK") == 0)) || fail "the reader's modifier reached the app"
(($(app_saw "$KEY_A") == 2)) || fail "a key under the reader's modifier reached the app"
await_lines "$READER_LOG" "key released=0 keysym=0x68 " 1 || fail "the grabbed shortcut was not reported"

if refusal=$(busctl --address="$BUS" call "$NAME" /org/freedesktop/a11y/Manager \
  org.freedesktop.a11y.KeyboardMonitor GrabKeyboard 2>&1); then
  fail "another process on the bus was let grab the keyboard"
fi
# busctl prints its own text for org.freedesktop.DBus.Error.AccessDenied.
[[ $refusal == *"Access denied"* ]] || fail "another process got '$refusal'"
app_tap "$KEY_A"
# Every report so far is in before the count below.
await_lines "$READER_LOG" "key released=1 keysym=0x61 keycode=$X_A" 3 || fail "A was not reported each time"

reader grab-all
LOG_LOCK_INPUT=1 "$LOCK_CLIENT" <&"$lock_fd" > "$LOCK_LOG" 2>&1 &
lock_pid=$!
PIDS+=("$lock_pid")
await_events "$LOCK_LOG" locked 1 "the lock"
await_events "$LOCK_LOG" keyboard-enter 1 "the lock surface"
locked_from=$(events "$READER_LOG" "key ")
key tap "$KEY_A"
await_events "$LOCK_LOG" "keyboard-key code=$KEY_A state=released" 1 "a full grab on the lock screen"
echo unlock >&"$lock_fd"
wait "$lock_pid"
await_active reader-window
# The reader's events arrive in order: the first after the lock shows that none was sent during it.
key tap "$KEY_M"
await_lines "$READER_LOG" "key released=1 keysym=0x6d keycode=$X_M" 2 || fail "no report after unlocking"
(($(events "$READER_LOG" "key ") == locked_from + 2)) || fail "keys were reported while the session was locked"

key press "$KEY_LEFTMETA"
key press "$KEY_LEFTALT"
key tap "$KEY_S"
key release "$KEY_LEFTALT"
key release "$KEY_LEFTMETA"
await_setting false
reader_gone() { ! kill -0 "$reader_pid" 2> /dev/null; }
await_until 200 0.05 reader_gone || fail "Super+Alt+S left the reader running"
await_until 200 0.05 name_is false || fail "the keyboard service stayed on the bus: $(name_owned)"
app_tap "$KEY_A"
# The app has all that was sent to it before that A: nothing from the full grab.
(($(app_saw "$KEY_M") == 2)) || fail "a full grab let M through to the app"
(($(app_saw "$KEY_LEFTMETA") + $(app_saw "$KEY_LEFTALT") + $(app_saw "$KEY_S") == 0)) \
  || fail "the keys of Super+Alt+S reached the app"

rm "$RT/bin/orca"
"$DESKTOP" settings-set input.accessibility.screen_reader true
await_log_count "$SHELL_LOG" "warning The screen reader was turned off: Orca is not installed" \
  || fail "the shell was not told why the reader went off"
await_setting false
name_is false || fail "a reader that cannot start left the keyboard service on the bus"

echo "orca started and stopped with the setting, got watched and grabbed keys, kept them from the app, was refused to" \
  "others and on the lock screen, and a missing orca turned the setting off with the reason"
