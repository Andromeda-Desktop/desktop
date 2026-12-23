#!/usr/bin/env bash
# Settings changed from search end to end: Enter on Magnification turns it off with the sheet still open, Right moves
# Magnified Size and Esc puts it back, a choice moves the dock to the left edge, and Lock Screen only opens Settings.
# Shots (switch, level, choices, left) and noctalia.log go to $OUT (default ./artifacts/launcher-settings).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/launcher-settings}
source "$(dirname "$0")/lib.sh"
boot_headless 1

with_noctalia '
  WAIT_S=5
  conf=$HOME/.local/state/andromeda/shell/overrides.toml
  wtype -s 3600000 &
  open_search() { "$NOCTALIA" msg panel-open launcher "$1" > /dev/null; settle_shell; }
  layer() { "$ANDROMEDA" layers --json | jq -e "[.. | objects | select(.namespace? == \"$1\" and .mapped == true)] | $2" > /dev/null; }
  saved() { [[ -f $conf ]] && grep -q "$1" "$conf"; }

  wait_for "the dock is not at the bottom" layer andromeda-dock "any(.width > .height)"
  open_search magnification
  wtype -k Return
  wait_for "Enter did not turn Magnification off" saved "^magnification = false"
  layer andromeda-panel "length > 0" || { echo "the sheet closed on a switch" >&2; exit 1; }
  settle_shell; grim "$OUT/switch.png"
  wtype -k Return
  wait_for "a second Enter did not turn Magnification on" eval "! grep -q \"^magnification = false\" \"$conf\""

  open_search "magnified size"
  wtype -k Return; wtype -k Right; wtype -k Right
  wait_for "Right did not move Magnified Size" saved "^magnification_scale = 1.55"
  settle_shell; grim "$OUT/level.png"
  wtype -k Escape
  wait_for "Esc did not put Magnified Size back" eval "! grep -q \"^magnification_scale\" \"$conf\""
  layer andromeda-panel "length > 0" || { echo "Esc on a level closed the sheet" >&2; exit 1; }

  open_search "dock position"
  wtype -k Return
  settle_shell; grim "$OUT/choices.png"
  wtype -k Down; wtype -k Return
  wait_for "the choice was not saved" saved "^position = \"left\""
  wait_for "the dock did not move to the left edge" layer andromeda-dock "any(.width < .height and .x == 0)"
  settle_shell; grim "$OUT/left.png"

  open_search "lock before suspend"
  wtype -k Return
  wait_for "Lock Before Suspend did not open Settings" eval \
    "\"$ANDROMEDA\" windows --json | jq -e '"'"'any(.[]; .title | test(\"Settings\"))'"'"' > /dev/null"
  ! saved lock_before_suspend || { echo "search changed a lock screen setting" >&2; exit 1; }
'
echo "PASS; artifacts: $OUT"
