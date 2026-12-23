#!/usr/bin/env bash
# Increase contrast gives windows a border of at least 2, so a tiled window moves in by 2, while
# dsk_settings_manager_v1 keeps reporting the border and blur the user set.
set -euo pipefail
readonly D=${ANDROMEDA_DESKTOP_CLIENT:-./build-debug/tests/desktop-client}
trap 'rm -f "$(dirname "$ANDROMEDA_CONFIG")/settings.toml"' EXIT

expect_setting() {
  local got=
  for _ in $(seq 40); do
    got=$("$D" settings-state | grep "^${1%%=*}=" || true)
    [[ $got == "$1"* ]] && return 0
    sleep 0.1
  done
  echo "expected '$1', got '$got'"
  return 1
}

window_x() { "$ANDROMEDA" windows --json | jq -r '.[] | select(.title == "contrast") | .x'; }

expect_x() {
  local got=
  for _ in $(seq 40); do
    "$ANDROMEDA" settle > /dev/null
    got=$(window_x)
    [[ $got == "$1" ]] && return 0
    sleep 0.1
  done
  echo "expected the window at x=$1, got x=$got"
  return 1
}

"$D" settings-set appearance.border_width 0
expect_setting "appearance.border_width=0"
expect_setting "appearance.blur.enabled=true"
"$ANDROMEDA_UNMAP_CLIENT" contrast 300 300 > /dev/null 2>&1 &
for _ in $(seq 80); do
  [[ -n $(window_x) ]] && break
  sleep 0.025
done
"$ANDROMEDA" settle > /dev/null
x=$(window_x)
"$D" settings-set appearance.increase_contrast true
"$D" settings-set appearance.reduce_transparency true
expect_setting "appearance.reduce_transparency=true"
expect_x $((x + 2))
expect_setting "appearance.border_width=0"
expect_setting "appearance.blur.enabled=true"
