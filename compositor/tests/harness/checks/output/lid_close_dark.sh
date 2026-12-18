#!/usr/bin/env bash
# harness: outputs=1
# A closed lid powers the built-in panel off while it stays on the desktop, with or without another display, so a
# laptop kept awake with its lid shut does not light a hidden screen. A DPMS wake does not light it under the lid; an
# open lid powers it back on.
set -euo pipefail

readonly OUTPUT_MANAGEMENT=${ANDROMEDA_OUTPUT_MANAGEMENT_CLIENT:-./build-debug/tests/output-management-client}

state_is() {
  local state=
  for _ in $(seq 40); do
    state=$("$ANDROMEDA" outputs --json | jq -r --arg n "$1" '.[] | select(.name == $n) | "\(.enabled) \(.powered)"')
    [[ $state == "$2" ]] && return 0
    sleep 0.1
  done
  echo "$3: $1 (enabled powered) is '$state', expected '$2'"
  exit 1
}

"$ANDROMEDA" output-create eDP-9 > /dev/null
state_is eDP-9 "true true" "a new panel"
"$OUTPUT_MANAGEMENT" apply enable eDP-9 1920 0 > /dev/null

"$ANDROMEDA" lid-test closed > /dev/null
state_is eDP-9 "true false" "lid closed with HEADLESS-1 on"
state_is HEADLESS-1 "true true" "lid closed"
"$ANDROMEDA" lid-test open > /dev/null
state_is eDP-9 "true true" "lid opened"

"$ANDROMEDA" msg output-disable:HEADLESS-1 > /dev/null
state_is HEADLESS-1 "false false" "HEADLESS-1 turned off"
"$ANDROMEDA" lid-test closed > /dev/null
state_is eDP-9 "true false" "lid closed with the panel the only display"
"$ANDROMEDA" msg dpms-on > /dev/null
"$ANDROMEDA" settle > /dev/null
state_is eDP-9 "true false" "dpms-on under a closed lid"
"$ANDROMEDA" lid-test open > /dev/null
state_is eDP-9 "true true" "lid opened on the only display"

echo "a closed lid powers the panel off on the desktop, alone or beside another display; an open lid lights it"
