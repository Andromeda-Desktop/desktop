#!/usr/bin/env bash
# harness: outputs=1
# A hidden app that a freeze hold pauses (memory.relief under low memory) wakes when the user opens something that may be
# meant for it: the second process of a browser hands its launch or link to the paused one, which must answer. A launch
# that names another app leaves it paused.
set -euo pipefail
source "$ANDROMEDA_REPO/../tests/headless.sh"

readonly USER_BUS=/run/user/$(id -u)/bus
if [[ ! -S $USER_BUS ]] || ! command -v systemd-run > /dev/null || ! python3 -c 'import dbus' 2> /dev/null; then
  echo "SKIP: needs the systemd user manager and python-dbus"
  exit 0
fi
readonly TESTS=$(dirname "$ANDROMEDA")/tests

RUNTIME_DIR=$(mktemp -d /tmp/qosopen.XXXXXXXX)
UNIT=app-qosopen-$$.scope
SERVER_PID=
userd() {
  XDG_RUNTIME_DIR=/run/user/$(id -u) DBUS_SESSION_BUS_ADDRESS=unix:path=$USER_BUS "$@"
}
cleanup() {
  userd systemctl --user stop "$UNIT" 2> /dev/null || true
  kill $(jobs -p) 2> /dev/null || true
  if [[ -n $SERVER_PID ]] && kill -0 "$SERVER_PID" 2> /dev/null; then
    kill -KILL "$SERVER_PID" 2> /dev/null || true
    wait "$SERVER_PID" 2> /dev/null || true
  fi
  rm -rf "$RUNTIME_DIR"
}
trap cleanup EXIT

readonly CONFIG=$RUNTIME_DIR/config.toml
readonly SOCKET=$RUNTIME_DIR/andromeda-wayland-0.sock
readonly BUS_NAME=org.andromeda.Compositor1.QosOpen$$
ln -s "$USER_BUS" "$RUNTIME_DIR/bus"
printf '[general]\nxwayland = false\nautostart = []\n' > "$CONFIG"
headless_compositor "$RUNTIME_DIR" 1 "$CONFIG" -uDBUS_SESSION_BUS_ADDRESS \
  ANDROMEDA_COMPOSITOR_BUS_NAME="$BUS_NAME" > "$RUNTIME_DIR/compositor.log" 2>&1 &
SERVER_PID=$!
fail() {
  echo "$*"
  tail -12 "$RUNTIME_DIR/compositor.log" | sed 's/^/  | /'
  exit 1
}
wait_compositor "$SERVER_PID" "$SOCKET" || fail "the private compositor never started"
private() {
  ANDROMEDA_SOCKET=$SOCKET XDG_RUNTIME_DIR=$RUNTIME_DIR WAYLAND_DISPLAY=wayland-0 "$@"
}
# await LABEL CMD...: polls CMD (no event reports a cgroup change to a script) for up to 10 s.
await() {
  local label=$1
  shift
  for _ in $(seq 200); do
    "$@" && return 0
    sleep 0.05
  done
  fail "$label"
}
await "the compositor never took its bus name" \
  eval 'busctl --address="unix:path=$USER_BUS" status "$BUS_NAME" > /dev/null 2>&1'

userd systemd-run --user --scope --quiet --unit="$UNIT" \
  env WAYLAND_DISPLAY=wayland-0 XDG_RUNTIME_DIR="$RUNTIME_DIR" "$TESTS/background-client" qos-open \
  > "$RUNTIME_DIR/client.log" 2>&1 &
await "the client never mapped" grep -qs '^mapped$' "$RUNTIME_DIR/client.log"
readonly CGROUP=/sys/fs/cgroup$(userd systemctl --user show -P ControlGroup "$UNIT")
frozen() { [[ $(awk '$1 == "frozen" {print $2}' "$CGROUP/cgroup.events") == "$1" ]]; }
private "$ANDROMEDA" msg workspace-switch:2 > /dev/null
private "$ANDROMEDA" settle > /dev/null

# The hold ends when its owner leaves the bus, so the holder stays.
coproc HOLDER {
  DBUS_SESSION_BUS_ADDRESS="unix:path=$USER_BUS" python3 -u -c '
import sys, dbus
apps = dbus.Interface(dbus.SessionBus().get_object(sys.argv[1], "/org/andromeda/Compositor1/Apps"),
                      "org.andromeda.Compositor1.Apps")
apps.HoldFreeze(sys.argv[2], "memory.relief")
print("held", flush=True)
sys.stdin.read()' "$BUS_NAME" "$UNIT"
}
read -r line <&"${HOLDER[0]}" || true
[[ ${line:-} == held ]] || fail "HoldFreeze failed"
await "the held client never froze" frozen 1

# A click on a dock: a layer surface that asks for a token, for the app id in $1 when it is set.
click() {
  local log=$RUNTIME_DIR/dock-${1:-any}.log
  env XDG_RUNTIME_DIR="$RUNTIME_DIR" WAYLAND_DISPLAY=wayland-0 ${1:+TOKEN_APP_ID="$1"} \
    "$TESTS/layer-client" HEADLESS-1 40 token-on-click > "$log" 2>&1 &
  local dock=$!
  await "the dock never mapped" eval 'private "$ANDROMEDA" layers --json | jq -e "length > 0" > /dev/null'
  private "$ANDROMEDA" settle > /dev/null
  private "$TESTS/pointer-client" 1280 720 move 640 20 click 272 > /dev/null
  await "the click got no token" grep -qs '^token ' "$log"
  private "$ANDROMEDA" settle > /dev/null
  kill "$dock"
  wait "$dock" 2> /dev/null || true
}
click org.example.Other
frozen 1 || fail "a launch that names another app woke the paused one"
click
await "opening something left the paused app frozen, so it never answers" frozen 0
echo "a paused hidden app wakes for an open that names no app and stays paused for another app's launch"
