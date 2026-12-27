#!/usr/bin/env bash
# The full-width on-screen keyboard takes the dock's place. A dock turned on while the keyboard is up must be there once
# the keyboard is closed, and one turned off meanwhile must not. Logs go to $OUT (default ./artifacts/keyboard-dock).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/keyboard-dock}
source "$(dirname "$0")/lib.sh"
rm -rf "$OUT"
boot_headless 1
cat >> "$RUNTIME/home/.config/andromeda/shell/config.toml" << 'TOML'

[dock]
place = "edge"
pinned = ["foot"]
TOML

with_noctalia '
  shown() { "$ANDROMEDA" layers --json | jq -e "any(.[]; .namespace == \"$1\" and .mapped)" > /dev/null; }
  hidden() { ! shown "$1"; }
  keyboard=andromeda-on-screen-keyboard

  "$NOCTALIA" msg dock-hide > /dev/null
  wait_for "the dock did not go" hidden andromeda-dock
  "$NOCTALIA" msg on-screen-keyboard-toggle
  wait_for "the keyboard did not open" shown "$keyboard"
  "$NOCTALIA" msg dock-show > /dev/null
  settle_shell
  shown andromeda-dock && { echo "FAIL: the dock is under the keyboard"; exit 1; }
  "$NOCTALIA" msg on-screen-keyboard-toggle
  wait_for "the dock turned on meanwhile is not there after the keyboard" shown andromeda-dock

  "$NOCTALIA" msg on-screen-keyboard-toggle
  wait_for "the dock did not step aside" hidden andromeda-dock
  "$NOCTALIA" msg dock-hide > /dev/null
  settle_shell
  "$NOCTALIA" msg on-screen-keyboard-toggle
  wait_for "the keyboard did not close" hidden "$keyboard"
  settle_shell
  shown andromeda-dock && { echo "FAIL: a dock that is turned off came back"; exit 1; }
  echo PASS
'
