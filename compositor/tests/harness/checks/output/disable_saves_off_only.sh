#!/usr/bin/env bash
# harness: outputs=2
# An output-management disable saves only enabled = false. wlroots sends a disabled head with zero scale, mode and
# position; saving those would bring the display back at scale 0 (clamped to 0.25) and mode 0x0.
set -euo pipefail

readonly OUTPUT_MANAGEMENT=${ANDROMEDA_OUTPUT_MANAGEMENT_CLIENT:-./build-debug/tests/output-management-client}
readonly SAVED=$(dirname "$ANDROMEDA_CONFIG")/displays.toml
printf '\n[include.optional]\nfiles = ["displays.toml"]\n' >> "$ANDROMEDA_CONFIG"
"$ANDROMEDA" msg config-reload > /dev/null

field() {
  "$ANDROMEDA" outputs --json | jq -r --arg n HEADLESS-2 ".[] | select(.name == \$n) | .$1"
}

until_field() {
  local got=
  for _ in $(seq 40); do
    got=$(field "$1")
    [[ $got == "$2" ]] && return 0
    sleep 0.1
  done
  echo "$3: HEADLESS-2 $1 is '$got', expected $2"
  exit 1
}

"$OUTPUT_MANAGEMENT" apply disable HEADLESS-2 > /dev/null
until_field enabled false "after the disable"
for _ in $(seq 40); do
  grep -q '^enabled = false' "$SAVED" 2> /dev/null && break
  sleep 0.1
done
section=$(awk '/^\[output\.HEADLESS-2\]/ { on = 1; next } /^\[/ { on = 0 } on' "$SAVED" 2> /dev/null || true)
if [[ $section != "enabled = false" ]]; then
  echo "the disable saved more than enabled = false:"
  sed 's/^/  | /' "$SAVED"
  exit 1
fi

"$ANDROMEDA" msg config-reload > /dev/null
"$OUTPUT_MANAGEMENT" apply enable HEADLESS-2 1920 0 > /dev/null
until_field enabled true "after the enable"
until_field scale 1.0 "after the enable"
echo "a disable saves only enabled = false"
