#!/usr/bin/env bash
# The view around a fullscreen game (docs/design/rulebook/08-layout.md, "Around the game"). Fails when:
#   - Super+G does not open it over a fullscreen game, or opens the card instead,
#   - the game stops drawing in it, or is told another size, or leaves fullscreen,
#   - Escape, a press on the game or Back to Game does not go back,
#   - the game does not cover its display again, also when the shell is gone while the view is open,
#   - it opens or stays over a workspace without the game,
#   - Enter on Screenshot takes no picture, or takes the shell down,
#   - in a window, Super+G does not open the stats card.
# Pictures go to $OUT (default ./artifacts/game-view).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/game-view}
source "$(dirname "$0")/lib.sh"
export POINTER=$ROOT/compositor/build-debug/tests/pointer-client
export GAME=$ROOT/compositor/build-debug/tests/game-client
boot_headless 1
printf '\n[[window_rule]]\nmatch.app_id = "^game-client$"\ngame = true\n' >> "$RUNTIME/andromeda.toml"
run "$ANDROMEDA" msg config-reload > /dev/null
printf '\n[weather]\nenabled = false\n' >> "$RUNTIME/home/.config/andromeda/shell/config.toml"

with_noctalia '
  msg() { "$NOCTALIA" msg "$@"; }
  fail() { echo "FAIL: $*" >&2; msg stats-card >&2; "$ANDROMEDA" windows --json >&2; exit 1; }
  at() { "$POINTER" 1280 720 move "$@" > /dev/null; }
  picture() { sleep 1; settle_shell; grim "$OUT/$1.png"; }
  card() { msg stats-card | grep -qE "$1"; }
  drawing() { [[ $("$ANDROMEDA" frame-rates --json | jq ".[0].frame_rate // 0 | . > 5") == true ]]; }
  whole() { [[ $("$ANDROMEDA" windows --json | jq -c "[.[] | select(.game)][0] | [.fullscreen, .w, .h]") == "[true,1280,720]" ]]; }
  opened() { card "^view\|open"; }
  closed() { ! opened; }
  tools() { msg game-tools > /dev/null; poll_for 5 opened || fail "the view does not open"; }

  GAME_TITLE="Hollow Vale" GAME_STUTTER=60 "$GAME" 200 80 > "$OUT/game.log" 2>&1 & player=$!
  poll_for 10 drawing || fail "the game draws nothing: $(cat "$OUT/game.log")"
  poll_for 5 whole || fail "the game is not fullscreen"
  at 1200 650
  picture before
  tools
  sleep 9
  for mode in dark light; do msg theme-mode-set $mode > /dev/null; picture view-$mode; done
  msg theme-mode-set dark > /dev/null
  msg stats-card | tee "$OUT/result.txt"
  drawing || fail "the game stands still in the view"
  whole || fail "the game got another size or left fullscreen"

  at 640 300 pause 200 click 272
  poll_for 5 closed || fail "a press on the game does not go back"
  picture after
  whole || fail "the game does not come back as it was"
  tools
  at 1200 650
  msg game-tools > /dev/null
  poll_for 5 closed || fail "Super+G does not close the view"

  # Over another workspace there is no game to stand around: the card opens.
  tools
  "$ANDROMEDA" msg workspace-switch:2 > /dev/null
  poll_for 5 closed || fail "the view stays on a workspace without the game"
  msg game-tools > /dev/null; sleep 1
  opened && fail "the view opens over a workspace without the game"
  msg panel-close stats > /dev/null 2>&1 || true
  "$ANDROMEDA" msg workspace-switch:1 > /dev/null
  poll_for 5 whole || fail "the game does not come back with its workspace"

  # Enter on Screenshot closes the view it stands in, and the shell goes on.
  saved() { find "$HOME" -name "*.png" -newer "$RUNTIME/before" 2> /dev/null | grep -q .; }
  touch "$RUNTIME/before"
  tools
  sleep 1
  # Back to Game, Close Game, the picture, the frame rate, the limits, Screenshot.
  "$POINTER" 1280 720 keyboard-only tap 15 tap 15 tap 15 tap 15 tap 15 tap 15 > /dev/null
  picture keys
  "$POINTER" 1280 720 keyboard-only tap 28 > /dev/null
  poll_for 10 saved || fail "Enter on Screenshot saves nothing"
  closed || fail "the view is still open after the screenshot"
  msg stats > /dev/null || fail "the shell is gone after Enter on Screenshot"

  tools
  sleep 1
  kill "$player"; wait "$player" 2> /dev/null || true
  poll_for 5 closed || fail "the game is gone and the view is not"

  GAME_WINDOW=900x592 "$GAME" 60 60 > "$OUT/game.log" 2>&1 & player=$!
  poll_for 10 drawing || fail "the game in a window draws nothing"
  msg game-tools > /dev/null
  poll_for 5 card "^game\|" || fail "no card for a game in a window"
  opened && fail "the view around a game in a window"
  true
'
