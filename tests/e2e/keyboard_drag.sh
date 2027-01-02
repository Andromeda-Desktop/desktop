#!/usr/bin/env bash
# Deck, the full on-screen keyboard, is dragged by its handle: a maximized window fits beside it where it rests, the
# dock is back once the keyboard is off its place, the place is kept for the next time, and two taps on the handle
# bring it back to the bottom. Logs and pictures go to $OUT (default ./artifacts/keyboard-drag).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/keyboard-drag}
source "$(dirname "$0")/lib.sh"
export POINTER=$ROOT/compositor/build-debug/tests/pointer-client
rm -rf "$OUT"
boot_headless 1
measured_at_scale_1
cat >> "$RUNTIME/home/.config/andromeda/shell/config.toml" << 'TOML'

[dock]
place = "edge"
pinned = ["foot"]
TOML

with_noctalia '
  keyboard=andromeda-on-screen-keyboard
  shown() { "$ANDROMEDA" layers --json | jq -e "any(.[]; .namespace == \"$1\" and .mapped)" > /dev/null; }
  hidden() { ! shown "$1"; }
  width=1280 height=720
  # The case is 48 in from its surface on every side.
  case_box() { "$ANDROMEDA" layers --json | jq -r ".[] | select(.namespace == \"$keyboard\" and .mapped) | \"\(.x + 48) \(.y + 48) \(.x + .w - 48) \(.y + .h - 48)\""; }
  window_box() { "$ANDROMEDA" windows --json | jq -r ".[] | select(.app_id == \"foot\") | \"\(.x) \(.y) \(.x + .w) \(.y + .h)\""; }
  # drag DX DY: moves the case by its handle, in steps as a hand does. It slides in as it opens, so it has to be at rest.
  drag() {
    local left top right bottom steps=() i
    settle_shell
    read -r left top right bottom < <(case_box)
    local x=$(((left + right) / 2)) y=$((top + 14))
    for i in {1..12}; do steps+=(move $((x + $1 * i / 12)) $((y + $2 * i / 12)) pause 16); done
    "$POINTER" "$width" "$height" move "$x" "$y" press 272 "${steps[@]}" release 272
    settle_shell
  }
  above() { local kl kt kr kb wl wt wr wb; read -r kl kt kr kb < <(case_box); read -r wl wt wr wb < <(window_box); ((wb <= kt && kt - wb < 40)); }
  below() { local kl kt kr kb wl wt wr wb; read -r kl kt kr kb < <(case_box); read -r wl wt wr wb < <(window_box); ((wt >= kb && wt - kb < 40)); }
  whole() { [[ $(window_box) == "$full" ]]; }

  # No title bar: the window is measured against the keyboard, and the bar above it does not count as its own.
  foot -o csd.preferred=none > /dev/null 2>&1 &
  has_window() { [[ -n $(window_box) ]]; }
  wait_for "foot did not open" has_window
  "$ANDROMEDA" msg window-toggle-maximize > /dev/null
  settle_shell
  full=$(window_box)
  "$NOCTALIA" msg dock-show > /dev/null
  wait_for "no dock" shown andromeda-dock

  "$NOCTALIA" msg on-screen-keyboard-toggle
  wait_for "the keyboard did not open" shown "$keyboard"
  wait_for "the window does not end above the keyboard" above
  wait_for "the dock did not step aside" hidden andromeda-dock
  grim "$OUT/bottom.png"

  drag 0 -400
  wait_for "the window does not start below the keyboard" below
  wait_for "the dock is not back" shown andromeda-dock
  grim "$OUT/top.png"

  "$NOCTALIA" msg on-screen-keyboard-toggle
  wait_for "the keyboard did not close" hidden "$keyboard"
  wait_for "the window is not whole again" whole
  "$NOCTALIA" msg on-screen-keyboard-toggle
  wait_for "the keyboard did not open again" shown "$keyboard"
  wait_for "the keyboard is not where it was left" below

  read -r left top right bottom < <(case_box)
  drag 0 $(((height - bottom - top) / 2))
  wait_for "the window is not whole behind the keyboard in the middle" whole
  settle_shell
  grim "$OUT/middle.png"

  read -r left top right bottom < <(case_box)
  "$POINTER" "$width" "$height" move $(((left + right) / 2)) $((top + 14)) click 272 pause 60 click 272
  wait_for "two taps on the handle did not bring it back" above
  echo PASS
'
