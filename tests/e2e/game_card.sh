#!/usr/bin/env bash
# The game's part of the stats card (docs/design/rulebook/08-layout.md, "Stats"). Fails when:
#   - the card shows it with no game open, or lacks it with one,
#   - it does not say how fast the game draws,
#   - a press on a frame limit does not limit the game, or the game has lost its limit the next time it starts,
#   - the pill does not show the frame rate while the game is open, or keeps it when the game is gone,
#   - opening the card makes the limit of a window rule the user's own,
#   - one press on Close Game closes the game, or two presses do not.
# Pictures go to $OUT (default ./artifacts/game-card).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/game-card}
source "$(dirname "$0")/lib.sh"
export POINTER=$ROOT/compositor/build-debug/tests/pointer-client
export GAME=$ROOT/compositor/build-debug/tests/game-client
boot_headless 1
printf '\n[[window_rule]]\nmatch.app_id = "^game-client$"\ngame = true\n' >> "$RUNTIME/andromeda.toml"
run "$ANDROMEDA" msg config-reload > /dev/null
printf '\n[weather]\nenabled = false\n\n[accessibility]\nui_scale = 1.0\n' >> "$RUNTIME/home/.config/andromeda/shell/config.toml"

with_noctalia '
  msg() { "$NOCTALIA" msg "$@"; }
  fail() { echo "FAIL: $*" >&2; msg stats-card >&2; "$ANDROMEDA" frame-rates --json >&2; exit 1; }
  at() { "$POINTER" 1280 720 move "$@" > /dev/null; }
  picture() { at 1200 650; sleep 1; settle_shell; grim "$OUT/$1.png"; }
  card() { msg stats-card | grep -qE "$1"; }
  play() { GAME_WINDOW=900x592 GAME_TITLE="Hollow Vale" GAME_STUTTER=60 "$GAME" 200 90 > "$OUT/game.log" 2>&1 & player=$!; drawing() { [[ $("$ANDROMEDA" frame-rates --json | jq ".[0].frame_rate // 0 | . > 5") == true ]]; }; poll_for 10 drawing || fail "the game draws nothing: $(cat "$OUT/game.log")"; }
  limited() { [[ $("$ANDROMEDA" frame-rates --json | jq ".[0].frame_limit") == "$1" ]]; }
  open_card() { msg panel-open stats > /dev/null 2>&1 || msg panel-toggle stats > /dev/null; poll_for 5 card "^Processor" || fail "the card does not open"; }
  shut() { msg panel-close stats > /dev/null 2>&1 || true; sleep 1; }

  open_card
  card "^game" && fail "a game in the card and none is open"
  shut
  says() { msg stats | grep -qE "$1"; }
  says "^[0-9]+%" || fail "the pill without a game: $(msg stats)"

  # The card shows the limit of a rule and saves nothing: only a press is a choice.
  sed -i "s/^game = true$/&\nframe_limit = 45/" "$RUNTIME/andromeda.toml"
  "$ANDROMEDA" msg config-reload > /dev/null
  play
  open_card
  poll_for 5 card "^limit\|45\|" || fail "the card does not show the limit of the rule"
  sleep 1
  grep -rqs frame_limits "$RUNTIME/home/.local/state" && fail "opening the card saves a limit nobody chose"
  shut
  kill "$player"; wait "$player" 2> /dev/null || true
  sed -i "/^frame_limit = 45$/d" "$RUNTIME/andromeda.toml"
  "$ANDROMEDA" msg config-reload > /dev/null

  play
  poll_for 5 says "^[0-9]+fps" || fail "the pill does not show the frame rate: $(msg stats)"
  picture pill
  open_card
  poll_for 5 card "^frame-rate\|[0-9]+" || fail "the card does not say how fast the game draws"
  sleep 11
  for mode in dark light; do msg theme-mode-set $mode > /dev/null; picture card-$mode; done
  msg stats-card | tee "$OUT/result.txt"

  # The second of Off, 60 and 30.
  at 470 214 pause 200 click 272
  poll_for 5 limited 60.0 || fail "the press on 60 does not limit the game"
  poll_for 5 card "^limit\|60\|" || fail "the card does not say the limit"
  sleep 2; picture limited
  kill "$player"; wait "$player" 2> /dev/null || true
  gone() { ! card "^game"; }
  poll_for 5 gone || fail "the game is gone and the card still shows it"
  poll_for 5 says "^[0-9]+%" || fail "the pill keeps the frame rate without a game: $(msg stats)"
  shut
  play
  poll_for 5 limited 60.0 || fail "the game starts again without its limit"
  open_card
  poll_for 5 card "^limit\|60\|" || fail "the card has not kept the limit"
  picture kept
  at 370 214 pause 200 click 272
  poll_for 5 limited 0.0 || fail "the press on Off keeps the limit"

  # A picture of the game without the card in it.
  saved() { find "$HOME" -name "*.png" -newer "$RUNTIME/before" 2> /dev/null | grep -m1 . > "$RUNTIME/saved"; }
  touch "$RUNTIME/before"
  at 366 266 pause 200 click 272
  poll_for 10 saved || fail "the press on Screenshot saves nothing"
  cp "$(cat "$RUNTIME/saved")" "$OUT/saved.png"
  open_card; sleep 1

  at 574 266 pause 200 click 272
  sleep 1; picture close
  kill -0 "$player" 2> /dev/null || fail "one press closes the game"
  at 574 266 pause 200 click 272
  ended() { ! kill -0 "$player" 2> /dev/null; }
  poll_for 5 ended || fail "two presses do not close the game"
'
