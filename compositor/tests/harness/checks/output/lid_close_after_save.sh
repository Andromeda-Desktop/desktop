#!/usr/bin/env bash
# harness: outputs=1
# The lid closes right after Settings saves lid_close. The save's reload queues a configured commit on the lit panel
# that waits for its page flip; the lid pass then turns the panel off, so no flip comes. The commit must still run:
# the compositor settles with the panel held.
set -euo pipefail

readonly OUTPUT_MANAGEMENT=${ANDROMEDA_OUTPUT_MANAGEMENT_CLIENT:-./build-debug/tests/output-management-client}
readonly DESKTOP=${ANDROMEDA_DESKTOP_CLIENT:-./build-debug/tests/desktop-client}
printf '\n[include.optional]\nfiles = ["displays.toml"]\n' >> "$ANDROMEDA_CONFIG"
"$ANDROMEDA" msg config-reload > /dev/null

"$ANDROMEDA" output-create eDP-9 > /dev/null
"$ANDROMEDA" settle > /dev/null
"$OUTPUT_MANAGEMENT" apply enable HEADLESS-1 0 0 > /dev/null
"$OUTPUT_MANAGEMENT" apply enable eDP-9 1920 0 > /dev/null
"$DESKTOP" property-set eDP-9 lid_close disable > /dev/null
"$ANDROMEDA" lid-test closed > /dev/null
"$ANDROMEDA" settle > /dev/null
state=$("$ANDROMEDA" outputs --json | jq -r '.[] | select(.name == "eDP-9") | .enabled')
[[ $state == false ]] || { echo "the closed lid left eDP-9 enabled = $state"; exit 1; }

echo "a lid close right after a lid_close save settles with the panel held"
