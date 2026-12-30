#!/usr/bin/env bash
# Agent sessions: each is a compositor of its own with its own display. The stop key stops every session before its
# press is answered, also while the screen is locked; a session goes on where it was, a second press ends it, and none
# outlives the user's compositor.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"
source "$ANDROMEDA_REPO/../tests/headless.sh"

readonly LOCK_CLIENT="${ANDROMEDA_LOCK_CLIENT:-./build-debug/tests/lock-client}"
readonly LOCK_LOG="$ANDROMEDA_RUNTIME_DIR/lock-client.log"
readonly KEY_ESC=1 KEY_LEFTCTRL=29 KEY_LEFTMETA=125
PRIVATE=$(mktemp -d /tmp/uma.XXXXXXXX)
STARTED=()
cleanup() {
  ((${#STARTED[@]} == 0)) || kill -KILL "${STARTED[@]}" 2> /dev/null || true
  rm -rf "$PRIVATE"
}
trap cleanup EXIT

sessions() { "$ANDROMEDA" agent-sessions --json; }
key() { "$ANDROMEDA" seat-key-test "$1" "$2" > /dev/null; }
stop_key() {
  key press "$KEY_LEFTMETA"
  key press "$KEY_LEFTCTRL"
  key tap "$KEY_ESC"
}
release_mods() {
  key release "$KEY_LEFTCTRL"
  key release "$KEY_LEFTMETA"
}
process_state() { sed -n 's/^State:\t\(.\).*/\1/p' "/proc/$1/status" 2> /dev/null || true; }
is_gone() { [[ ! -e /proc/$1 || $(process_state "$1") == Z ]]; }
no_sessions() { [[ $(sessions) == "[]" ]]; }
fail() {
  echo "$1: $(sessions)"
  exit 1
}

# Without a session the key still reaches the agent service, which holds the agents in the user's own windows.
python3 - "$ANDROMEDA_RUNTIME_DIR/andromeda-provider-wayland-0.sock" > "$PRIVATE/provider" << 'PY' &
import json, socket, sys
client = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
client.settimeout(20)
client.connect(sys.argv[1])
for line in client.makefile("r", encoding="utf-8"):
    op = json.loads(line)["op"]
    print(op, flush=True)
    if op == "stop_agents":
        break
PY
provider=$!
STARTED+=("$provider")
await_until 100 0.05 grep -q snapshot "$PRIVATE/provider" || fail "the provider sent no snapshot"
stop_key
release_mods
await_until 100 0.05 grep -q stop_agents "$PRIVATE/provider" || fail "the stop key did not reach the agent service"
wait "$provider"

first=$("$ANDROMEDA" agent-session-start 1600x900 --json)
pid=$(jq -r .pid <<< "$first")
display=$(jq -r .display <<< "$first")
STARTED+=("$pid")
[[ $(jq -r .state <<< "$first") == running ]] || fail "the reply is not a running session"
[[ -S $ANDROMEDA_RUNTIME_DIR/$display ]] || fail "no display $display"

own() { ANDROMEDA_SOCKET=$ANDROMEDA_RUNTIME_DIR/andromeda-$display.sock "$ANDROMEDA" "$@"; }
size=$(own outputs --json | jq -c '.[0].modes[] | select(.current) | [.width, .height]')
[[ $size == "[1600,900]" ]] || fail "the session's screen is $size"

mkfifo "$ANDROMEDA_RUNTIME_DIR/lock-control"
exec {lock_fd}<> "$ANDROMEDA_RUNTIME_DIR/lock-control"
"$LOCK_CLIENT" <&"$lock_fd" > "$LOCK_LOG" 2>&1 &
await_events "$LOCK_LOG" locked 1 "the lock client"
[[ $(sessions | jq -r '.[0].state') == running ]] || fail "locking the screen stopped the session"

stop_key
[[ $(process_state "$pid") == T ]] || fail "the stop key left the session in state $(process_state "$pid")"
[[ $(sessions | jq -r '.[0].state') == frozen ]] || fail "the session is not frozen"
release_mods
echo unlock >&"$lock_fd"
await_events "$LOCK_LOG" unlocked 1 "the lock client"
if "$ANDROMEDA" agent-session-start 1920x1080 > /dev/null 2>&1; then
  fail "a session started while the user has the agents stopped"
fi

"$ANDROMEDA" agent-session-resume "$(sessions | jq -r ".[0].id")" > /dev/null
own outputs --json > /dev/null || fail "the resumed session does not answer"
[[ $(sessions | jq -r '.[0].state') == running ]] || fail "the session did not go on"

stop_key
key tap "$KEY_ESC"
release_mods
await_until 100 0.05 no_sessions || fail "the second press did not end the session"
await_until 100 0.05 is_gone "$pid" || fail "the session's process is still there"
[[ ! -e $ANDROMEDA_RUNTIME_DIR/$display ]] || fail "the display of the ended session is still there"

second=$("$ANDROMEDA" agent-session-start 1920x1080 --json)
STARTED+=("$(jq -r .pid <<< "$second")")
"$ANDROMEDA" agent-session-end "$(jq -r .id <<< "$second")" > /dev/null
await_until 100 0.05 no_sessions || fail "agent-session-end did not end the session"

# A user's compositor of its own to kill: the harness checks how its own one ends.
headless_compositor "$PRIVATE" 1 "$ANDROMEDA_CONFIG" -uDBUS_SESSION_BUS_ADDRESS > "$PRIVATE/compositor.log" 2>&1 &
owner=$!
STARTED+=("$owner")
wait_compositor "$owner" "$PRIVATE/andromeda-wayland-0.sock" || fail "the private compositor did not start"
third=$(ANDROMEDA_SOCKET=$PRIVATE/andromeda-wayland-0.sock XDG_RUNTIME_DIR=$PRIVATE \
  "$ANDROMEDA" agent-session-start 1920x1080 --json)
pid=$(jq -r .pid <<< "$third")
STARTED+=("$pid")
kill -KILL "$owner"
await_until 100 0.05 is_gone "$pid" || {
  echo "the session outlived the user's compositor"
  exit 1
}
