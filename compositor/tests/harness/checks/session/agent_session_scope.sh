#!/usr/bin/env bash
# An agent session with the systemd user manager: it and the apps in it run in one scope; the stop key freezes that
# scope, resuming thaws it, a second press ends everything in it, and a new compositor ends a frozen session that a
# crashed one left. The commands that publish a session's environment are stand-ins, so the user's own session keeps its.
set -euo pipefail
source "$ANDROMEDA_REPO/../tests/headless.sh"

readonly USER_RUNTIME=/run/user/$(id -u)
if [[ ! -S $USER_RUNTIME/bus ]] || ! command -v systemd-run > /dev/null; then
  echo "SKIP: needs the systemd user manager"
  exit 0
fi
readonly KEY_ESC=1 KEY_LEFTCTRL=29 KEY_LEFTMETA=125

RUNTIME_DIR=$(mktemp -d /tmp/umscope.XXXXXXXX)
readonly SOCKET=$RUNTIME_DIR/andromeda-wayland-0.sock CONFIG=$RUNTIME_DIR/config.toml
UNIT=
SERVER_PID=
LISTENER=
userd() { XDG_RUNTIME_DIR=$USER_RUNTIME DBUS_SESSION_BUS_ADDRESS=unix:path=$USER_RUNTIME/bus systemctl --user "$@"; }
cleanup() {
  [[ -z $SERVER_PID ]] || kill -KILL "$SERVER_PID" 2> /dev/null || true
  [[ -z $UNIT ]] || userd kill --signal=KILL "$UNIT" 2> /dev/null || true
  [[ -z $UNIT ]] || userd stop "$UNIT" 2> /dev/null || true
  [[ -z $LISTENER ]] || kill "$LISTENER" 2> /dev/null || true
  rm -rf "$RUNTIME_DIR"
}
trap cleanup EXIT
fail() {
  echo "$*"
  tail -15 "$RUNTIME_DIR/compositor.log" | sed 's/^/  | /'
  exit 1
}
await() {
  local label=$1
  shift
  for _ in $(seq 200); do
    "$@" && return 0
    sleep 0.05 # no event reports a cgroup change to a script
  done
  fail "$label"
}

mkdir "$RUNTIME_DIR/bin"
for stub in systemctl dbus-update-activation-environment; do
  printf '#!/bin/sh\necho "%s $*" >> "%s/stubs.log"\n' "$stub" "$RUNTIME_DIR" > "$RUNTIME_DIR/bin/$stub"
  chmod +x "$RUNTIME_DIR/bin/$stub"
done
ln -s "$USER_RUNTIME/bus" "$RUNTIME_DIR/bus"
printf '[general]\nxwayland = false\nautostart = []\n' > "$CONFIG"

# The compositor starts only when it can report that it is ready.
python3 -c 'import os, socket, sys
s = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
s.bind(sys.argv[1])
while s.recv(4096): pass' "$RUNTIME_DIR/notify" &
LISTENER=$!

start_compositor() {
  headless_compositor "$RUNTIME_DIR" 1 "$CONFIG" -uDBUS_SESSION_BUS_ADDRESS PATH="$RUNTIME_DIR/bin:$PATH" \
    ANDROMEDA_COMPOSITOR_BUS_NAME="org.andromeda.Compositor1.AgentScope$$" NOTIFY_SOCKET="$RUNTIME_DIR/notify" \
    -- bash -c 'export SYSTEMD_EXEC_PID=$$; exec "$@"' _ >> "$RUNTIME_DIR/compositor.log" 2>&1 &
  SERVER_PID=$!
}
own() { ANDROMEDA_SOCKET=$SOCKET XDG_RUNTIME_DIR=$RUNTIME_DIR "$ANDROMEDA" "$@"; }
sessions() { own agent-sessions --json; }
key() { own seat-key-test "$1" "$2" > /dev/null; }
stop_key() {
  key press "$KEY_LEFTMETA"
  key press "$KEY_LEFTCTRL"
  key tap "$KEY_ESC"
  key release "$KEY_LEFTCTRL"
  key release "$KEY_LEFTMETA"
}
# start_session: sets PID, UNIT and CGROUP of a new session, and APP of a program in it.
start_session() {
  local started
  started=$(own agent-session-start 1280x720 --json)
  PID=$(jq -r .pid <<< "$started")
  CGROUP=/sys/fs/cgroup$(cut -d: -f3 "/proc/$PID/cgroup")
  UNIT=$(basename "$CGROUP")
  [[ $UNIT == app-andromeda-agent-*-wayland-0-*.scope ]] || { UNIT= && fail "the session runs in $CGROUP"; }
  ANDROMEDA_SOCKET=$RUNTIME_DIR/andromeda-$(jq -r .display <<< "$started").sock "$ANDROMEDA" msg "spawn:sleep 973" > /dev/null
  await "the session's app is not in its scope" app_in_scope
}
app_in_scope() {
  local pid
  while read -r pid; do
    if [[ $(tr '\0' ' ' < "/proc/$pid/cmdline" 2> /dev/null) == "sleep 973 " ]]; then
      APP=$pid
      return 0
    fi
  done < <(find "$CGROUP" -name cgroup.procs -exec cat {} + 2> /dev/null)
  return 1
}
frozen() { [[ $(awk '$1 == "frozen" {print $2}' "$CGROUP/cgroup.events") == "$1" ]]; }
is_gone() { [[ ! -e /proc/$1 ]]; }
no_unit() { [[ $(userd show -P ActiveState "$UNIT") != active ]]; }

for _ in $(seq 200); do [[ -S $RUNTIME_DIR/notify ]] && break; sleep 0.01; done
start_compositor
wait_compositor "$SERVER_PID" "$SOCKET" || fail "the private compositor never started"

start_session
stop_key
await "the stop key did not freeze the scope" frozen 1
own agent-session-resume "$(sessions | jq -r ".[0].id")" > /dev/null
await "resuming did not thaw the scope" frozen 0
[[ $(sessions | jq -r '.[0].state') == running ]] || fail "the session did not go on: $(sessions)"
stop_key
await "the second stop did not freeze the scope" frozen 1
stop_key
await "the session's process is still there" is_gone "$PID"
await "the session's app outlived it" is_gone "$APP"
await "the scope is still there" no_unit

start_session
stop_key
await "the stop key did not freeze the scope" frozen 1
kill -KILL "$SERVER_PID"
wait "$SERVER_PID" 2> /dev/null || true
is_gone "$PID" && fail "the frozen session did not outlive the crash, so nothing is left to end"
rm -f "$SOCKET"
start_compositor
wait_compositor "$SERVER_PID" "$SOCKET" || fail "the compositor did not start again"
await "a new compositor left the old session's process" is_gone "$PID"
await "a new compositor left the old session's app" is_gone "$APP"
await "a new compositor left the old session's scope" no_unit
echo "an agent session's scope freezes, thaws, ends with everything in it, and is ended after a crash"
