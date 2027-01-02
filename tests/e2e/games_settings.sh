#!/usr/bin/env bash
# Settings > Games. Fails when:
#   - Fast does not let games tear on the display, or Smooth does not take it back,
#   - Cool does not limit a game that is open to 60 frames a second, or limits one with a limit of its own,
#   - Cool forgets the open game when the shell starts again,
#   - a game that was played is not on the page, or stays there once it is removed,
#   - a switch does not change what the bar shows while a game is open.
# Pictures go to $OUT (default ./artifacts/games-settings).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/games-settings}
source "$(dirname "$0")/lib.sh"
export POINTER=$ROOT/compositor/build-debug/tests/pointer-client
export GAME=$ROOT/compositor/build-debug/tests/game-client
boot_headless 1
printf '\n[include.optional]\nfiles = ["displays.toml"]\n\n[[window_rule]]\nmatch.app_id = "^game-client$"\ngame = true\n' >> "$RUNTIME/andromeda.toml"
run "$ANDROMEDA" msg config-reload > /dev/null
printf '\n[weather]\nenabled = false\n\n[accessibility]\nui_scale = 1.0\n' >> "$RUNTIME/home/.config/andromeda/shell/config.toml"
with_noctalia '
  fail() { echo "FAIL: $*" >&2; "$ANDROMEDA" frame-rates --json >&2; "$NOCTALIA" msg stats >&2; exit 1; }
  at() { "$POINTER" 1280 720 move "$@" > /dev/null; }
  press() { at "$@" pause 200 click 272; }
  picture() { at 1270 400; sleep 1; settle_shell; grim "$OUT/$1.png"; }
  limited() { [[ $("$ANDROMEDA" frame-rates --json | jq ".[0].frame_limit") == "$1" ]]; }
  tears() { grep -qs "tearing = true" "$RUNTIME/displays.toml"; }
  whole() { ! tears; }
  shell=$(jobs -p | head -n1)
  ruled() { "$ANDROMEDA" windows --json | jq -e "any(.[]; .frame_limit_ruled)" > /dev/null; }
  says() { "$NOCTALIA" msg stats | grep -qE "$1"; }
  GAME_WINDOW=640x360 GAME_TITLE="Hollow Vale" "$GAME" 200 100 > "$OUT/game.log" 2>&1 & player=$!
  poll_for 10 limited 0.0 || fail "the game draws nothing: $(cat "$OUT/game.log")"
  "$NOCTALIA" msg settings-open games > /dev/null
  picture smooth-dark
  press 756 290
  poll_for 5 tears || fail "Fast does not let games tear"
  picture fast-dark
  press 1032 290
  poll_for 5 whole || fail "Cool leaves the tearing on"
  poll_for 5 limited 60.0 || fail "Cool does not limit the open game"
  picture cool-dark
  ruled && fail "the limit of Cool counts as one of a window rule"

  # The new shell finds the limit that the old one set, and may not take it for one of a rule.
  kill "$shell"; wait "$shell" 2> /dev/null || true
  "$NOCTALIA" > "$OUT/noctalia-again.log" 2>&1 & shell=$!
  open_games() { "$NOCTALIA" msg settings-open games > /dev/null 2>&1; }
  poll_for 10 open_games || fail "the shell does not start again"
  picture again-dark
  press 1032 290
  sleep 1
  limited 60.0 || fail "Cool drops the limit of the open game after the shell started again"
  "$NOCTALIA" msg theme-mode-set light > /dev/null
  picture cool-light
  "$NOCTALIA" msg theme-mode-set dark > /dev/null
  # The page is built again in the new colors, and a press while that goes on is lost.
  sleep 1
  settle_shell
  press 480 290
  poll_for 5 limited 0.0 || fail "Smooth keeps the limit"

  poll_for 5 says "^[0-9]+fps" || fail "the bar does not show the frame rate"
  at 756 400 notch 1 notch 1 notch 1 notch 1 notch 1 notch 1 notch 1 notch 1
  picture end
  press 1054 574 # In the system bar while a game is open: its values come below
  picture opened
  at 756 400 notch 1 notch 1 notch 1 notch 1 notch 1 notch 1 notch 1 notch 1
  picture values
  press 1161 338 # Frame Rate
  no_rate() { ! says "fps"; }
  poll_for 5 no_rate || fail "the switch leaves the frame rate in the bar"
  kill "$player"; wait "$player" 2> /dev/null || true

  # Its name stays when it is closed, until it is removed.
  "$NOCTALIA" msg settings-open games > /dev/null # from the top again
  picture closed
  press 630 605 # Remove
  gone() { ! grep -rqs "Hollow Vale" "$RUNTIME/home/.local/state"; }
  poll_for 5 gone || fail "a removed game is still kept"
'
echo "PASS; pictures: $OUT"
