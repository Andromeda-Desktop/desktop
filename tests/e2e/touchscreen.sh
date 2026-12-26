#!/usr/bin/env bash
# The touchscreen switch, on a pretend touchscreen: the launcher turns it off and on, Settings shows it on Keyboard and
# mouse, and without a mouse Settings says why it stays on. The compositor's own part is
# compositor/tests/harness/checks/input/touchscreen_off.sh, run first. Shots, light and dark, go to $OUT.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
bash "$ROOT/compositor/tests/harness/check.sh" "$ROOT/compositor/build-debug/andromeda" input/touchscreen_off -v
OUT=${OUT:-$(pwd)/artifacts/touchscreen}
source "$(dirname "$0")/lib.sh"
boot_headless 1
export CLIENT=$ROOT/compositor/build-debug/tests/desktop-client

with_noctalia '
  touch_is() { "$CLIENT" settings-state | grep -E "^input.touch.enabled=$1( |$)" > /dev/null; }
  press_switch() { open_launcher touchscreen; wtype -k Return; settle_shell; }
  "$ANDROMEDA" touch-test screen on > /dev/null
  "$ANDROMEDA" touch-test mouse on > /dev/null
  settle_shell

  press_switch
  wait_for "the launcher did not turn the touchscreen off" touch_is false
  press_switch
  wait_for "the launcher did not turn the touchscreen on again" touch_is true
  "$NOCTALIA" msg panel-close > /dev/null

  for mode in dark light; do
    "$NOCTALIA" msg theme-mode-set "$mode" > /dev/null
    "$NOCTALIA" msg settings-open mouse > /dev/null
    settle_shell; sleep 1 # real time: the window maps and paints
    stable_grim "$OUT/settings-$mode.png"
  done
  "$ANDROMEDA" touch-test mouse off > /dev/null
  settle_shell; sleep 0.5
  stable_grim "$OUT/settings-no-mouse-light.png"
'
echo "PASS; artifacts: $OUT"
