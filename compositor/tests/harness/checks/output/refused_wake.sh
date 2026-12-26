#!/usr/bin/env bash
# harness: outputs=1
# A display that refuses to come up when the lid opens (or at resume, which takes the same path) must not count as lit:
# input wakes displays only while none is lit, so the panel stayed black until a hotplug. It counts as switched off,
# and the next input lights it.
set -euo pipefail

source "$ANDROMEDA_HARNESS_LIB"

readonly POINTER=${ANDROMEDA_POINTER_CLIENT:-./build-debug/tests/pointer-client}

powered() { "$ANDROMEDA" outputs --json | jq -r '.[] | select(.name == "eDP-9") | "\(.enabled) \(.powered)"'; }
await_powered() {
  for _ in $(seq 40); do
    [[ $(powered) == "$1" ]] && return 0
    sleep 0.1
  done
  echo "$2: eDP-9 (enabled powered) is '$(powered)', expected '$1'"
  exit 1
}

"$ANDROMEDA" output-create eDP-9 > /dev/null
await_powered "true true" "a new panel"
"$ANDROMEDA" msg output-disable:HEADLESS-1 > /dev/null
"$ANDROMEDA" lid-test closed > /dev/null
await_powered "true false" "lid closed"
"$ANDROMEDA" settle > /dev/null

"$ANDROMEDA" output-fail-next-commit configured > /dev/null
mark=$(wc -l < "$ANDROMEDA_LOG")
"$ANDROMEDA" lid-test open > /dev/null
await_log_since "$mark" "output 'eDP-9': failed to commit configured state"
await_powered "true false" "after the panel refused to light up"
if tail -n +"$((mark + 1))" "$ANDROMEDA_LOG" | grep -q "output 'eDP-9': applied mode="; then
  echo "the panel came up although its commit was refused"
  exit 1
fi

mark=$(wc -l < "$ANDROMEDA_LOG")
"$POINTER" 1280 720 move 20 20
await_log_since "$mark" "output 'eDP-9': applied mode="
await_powered "true true" "after input"

echo "a panel that refused to light up counts as off, and the next input lights it"
