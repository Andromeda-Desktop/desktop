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
# Query what Settings actually reads; unrelated desktop history may legitimately keep a title.
played_state() {
  python3 -I - "$HOME/.local/state/andromeda/shell/state.toml" "$1" <<'PY'
import sys
import tomllib
with open(sys.argv[1], "rb") as source:
    entries = tomllib.load(source)["games"]["played"]
if not isinstance(entries, list) or not all(isinstance(row, str) for row in entries):
    sys.exit("invalid games.played")
matching = [row for row in entries if row.partition(" ")[0] == "game-client"]
expected = ["game-client Hollow Vale"] if sys.argv[2] == "present" else []
sys.exit(matching != expected)
PY
}
export -f played_state

BEFORE_NOCTALIA=start_a11y_bus with_noctalia '
  fail() { echo "FAIL: $*" >&2; "$ANDROMEDA" frame-rates --json >&2; "$NOCTALIA" msg stats >&2; exit 1; }
  at() { "$POINTER" 1280 720 move "$@" > /dev/null; }
  # Use the rendered control and the CURRENT Settings origin. After shell restart the bar
  # can map after Settings and move it, even on a fixed 1280x720 output.
  control() { python3 -I "$A11Y_DIR/a11y_press.py" "$1" "$OUT/tree.txt" --window Settings "${@:2}"; }
  settings_box() {
    "$ANDROMEDA" windows --json | jq -er "map(select(.app_id == \"dev.andromeda.Settings\" and .visible and .w > 0 and .h > 0)) |
      if length == 1 then .[0] | [.x,.y,.w,.h] | @tsv else error(\"expected one visible Settings window\") end"
  }
  click_control() {
    local pt win px py wx wy ww wh
    pt=$(control "$1" --center) || fail "no center for $1"
    win=$(settings_box) || fail "no unique visible Settings window"
    read -r px py <<< "$pt"
    read -r wx wy ww wh <<< "$win"
    ((px >= 0 && py >= 0 && px < ww && py < wh)) || fail "$1 outside Settings: $pt in $win"
    echo "pointer $1: window $win local $pt -> $((wx + px)) $((wy + py))"
    at "$((wx + px))" "$((wy + py))" pause 200 click 272
    settle_shell
  }
  scroll_page() {
    local win wx wy ww wh
    win=$(settings_box) || fail "no unique visible Settings window"
    read -r wx wy ww wh <<< "$win"
    # The page scrolls separately from the navigation sidebar on the left.
    at "$((wx + ww * 3 / 4))" "$((wy + wh / 2))" notch 1 notch 1 notch 1 notch 1 notch 1 notch 1 notch 1 notch 1
  }
  feel() { A11Y_ROLE="radio button" click_control "$1"; A11Y_ROLE="radio button" control "$1" --checked || fail "$1 not selected"; }
  picture() { at 1270 400; sleep 1; settle_shell; grim "$OUT/$1.png"; }
  limited() { [[ $("$ANDROMEDA" frame-rates --json | jq ".[0].frame_limit") == "$1" ]]; }
  tears() { grep -qs "tearing = true" "$RUNTIME/displays.toml"; }
  whole() { ! tears; }
  shell=$! # with_noctalia starts the shell after the private accessibility bus
  ruled() { "$ANDROMEDA" windows --json | jq -e "any(.[]; .frame_limit_ruled)" > /dev/null; }
  says() { "$NOCTALIA" msg stats | grep -qE "$1"; }
  GAME_WINDOW=640x360 GAME_TITLE="Hollow Vale" "$GAME" 200 100 > "$OUT/game.log" 2>&1 & player=$!
  poll_for 10 limited 0.0 || fail "the game draws nothing: $(cat "$OUT/game.log")"
  "$NOCTALIA" msg settings-open games > /dev/null
  picture smooth-dark
  feel Fast
  poll_for 5 tears || fail "Fast does not let games tear"
  picture fast-dark
  feel Cool
  poll_for 5 whole || fail "Cool leaves the tearing on"
  poll_for 5 limited 60.0 || fail "Cool does not limit the open game"
  picture cool-dark
  ruled && fail "the limit of Cool counts as one of a window rule"

  # The new shell finds the limit that the old one set, and may not take it for one of a rule.
  kill "$shell"; wait "$shell" 2> /dev/null || true
  "$NOCTALIA" > "$OUT/noctalia-again.log" 2>&1 & shell=$!
  open_games() { "$NOCTALIA" msg settings-open games > /dev/null 2>&1; }
  poll_for 10 open_games || fail "the shell does not start again"
  poll_for 10 bar_mapped || fail "the restarted shell did not map its bar"
  settle_shell
  picture again-dark
  # Observe the restored selection before touching it; clicking Cool would reapply the cap.
  A11Y_ROLE="radio button" control Cool --checked || fail "Cool is not restored after shell restart"
  limited 60.0 || fail "Cool drops the limit of the open game after the shell started again"
  "$NOCTALIA" msg theme-mode-set light > /dev/null
  picture cool-light
  "$NOCTALIA" msg theme-mode-set dark > /dev/null
  settle_shell
  feel Smooth
  poll_for 5 limited 0.0 || fail "Smooth keeps the limit"

  poll_for 5 says "^[0-9]+fps" || fail "the bar does not show the frame rate"
  scroll_page
  picture end
  click_control "In the system bar while a game is open"
  picture opened
  scroll_page
  picture values
  click_control "Frame Rate"
  no_rate() { ! says "fps"; }
  poll_for 5 no_rate || fail "the switch leaves the frame rate in the bar"
  kill "$player"; wait "$player" 2> /dev/null || true

  # Its name stays when it is closed, until it is removed.
  "$NOCTALIA" msg settings-open games > /dev/null # from the top again
  picture closed
  poll_for 5 played_state present || fail "closed game was not kept in games.played before Remove"
  click_control "Remove Hollow Vale"
  if ! poll_for 5 played_state absent; then
    picture after-remove
    grep -rlF "Hollow Vale" "$HOME/.local/state" >&2 || true
    fail "a removed game is still kept in games.played"
  fi
  # A last-used title can remain elsewhere. Report which file the old recursive check
  # would have matched, without treating another history file as the Games list.
  grep -rlF "Hollow Vale" "$HOME/.local/state" || true
'
echo "PASS; pictures: $OUT"
