#!/usr/bin/env bash
# Show Desktop (the eye of the logo) in a bar that comes without it: Settings > System Bar > Add Widget lists it, it goes
# on the bar at once, a press minimizes the workspace's windows and the next one brings them back, and it comes off again.
# Runs in the bar of islands and in the macOS menu bar. The presses go through the accessibility tree, so they need no
# places on the screen.
# Pictures go to $OUT (default ./artifacts/bar-add-show-desktop).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/bar-add-show-desktop}
source "$(dirname "$0")/lib.sh"
UNMAP=$ROOT/compositor/build-debug/tests/unmap-client
boot_headless 1
printf '\n[layout]\nmode = "floating"\n' >> "$RUNTIME/andromeda.toml"
run "$ANDROMEDA" msg config-reload > /dev/null
printf '\n[weather]\nenabled = false\n' >> "$RUNTIME/home/.config/andromeda/shell/config.toml"

BEFORE_NOCTALIA='start_a11y_bus' with_noctalia '
  fail() { echo "FAIL: $*" >&2; exit 1; }
  minimized_is() { [[ $("$ANDROMEDA" windows --json | jq -r ".[] | select(.title == \"desk-a\") | .minimized") == "$1" ]]; }
  on_bar() { grep -qs show_desktop "$RUNTIME/home/.local/state/andromeda/shell/overrides.toml"; }
  off_bar() { ! on_bar; }
  wait_for "the shell did not publish its tree" eval "grep -q \"accessibility tree published\" \"$OUT/noctalia.log\""
  APP_ID=desk-a FILL_COLOR=0xFF3060C0 "'"$UNMAP"'" desk-a 600 400 > "$OUT/client.log" 2>&1 &
  WAIT_S=5 wait_for "the window did not map" minimized_is false

  adds_and_removes() { # NAME
    off_bar || fail "$1: the bar comes with Show Desktop"
    "$NOCTALIA" msg settings-open bar > /dev/null
    settle_shell
    press "Add Widget"
    grim "$OUT/$1-list.png"
    wtype "show desktop"
    sleep 0.5
    settle_shell
    grim "$OUT/$1-found.png"
    wtype -k Return
    WAIT_S=5 wait_for "$1: Add Widget did not put Show Desktop on the bar" on_bar
    settle_shell
    grim "$OUT/$1-added.png"
    "$NOCTALIA" msg settings-close > /dev/null
    settle_shell
    press "Show desktop"
    WAIT_S=3 wait_for "$1: the eye did not minimize the window" minimized_is true
    press "Show desktop"
    WAIT_S=3 wait_for "$1: a second press did not bring the window back" minimized_is false
    "$NOCTALIA" msg settings-open bar > /dev/null
    settle_shell
    press "Take Show Desktop off the bar"
    WAIT_S=5 wait_for "$1: Show Desktop did not come off the bar" off_bar
    "$NOCTALIA" msg settings-close > /dev/null
    settle_shell
  }
  adds_and_removes islands
  "$NOCTALIA" msg settings-open desktop-layout > /dev/null
  settle_shell
  press "macOS"
  adds_and_removes macos
'
echo "PASS; artifacts: $OUT"
