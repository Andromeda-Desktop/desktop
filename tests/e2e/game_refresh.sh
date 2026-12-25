#!/usr/bin/env bash
# Variable refresh for games (compositor/docs/user/outputs.md, "Variable refresh rate"). Needs a display that has it, so
# it skips on the headless backend as it comes. Fails when, with the default setting:
#   - a fullscreen game leaves the display at a fixed rate,
#   - a fullscreen app that is no game, a game in a window or a game on another workspace has it on.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/game-refresh}
source "$(dirname "$0")/lib.sh"
CLIENT=$ROOT/compositor/build-debug/tests/unmap-client
boot_headless 1
sync_is() { [[ $(run "$ANDROMEDA" outputs --json | jq -r '.[0].adaptive_sync') == "$1" ]]; }
filled() { [[ $(run "$ANDROMEDA" windows --json | jq '[.[] | select(.fullscreen)] | length') == 1 ]]; }
fullscreen() { # APP_ID
  open_now() { [[ $(run "$ANDROMEDA" windows --json | jq length) == 1 ]]; }
  spawn env APP_ID="$1" "$CLIENT" window > "$OUT/client.log" 2>&1
  player=$!
  poll_for 8 open_now || { echo "FAIL: no window: $(cat "$OUT/client.log")"; exit 1; }
  run "$ANDROMEDA" msg window-toggle-fullscreen > /dev/null
  poll_for 5 filled || { echo "FAIL: the window does not fill the display"; exit 1; }
}
over() { kill "$player"; wait "$player" 2> /dev/null || true; }
sync_is null && { echo "SKIP: the display has no variable refresh"; exit 77; }
sync_is false || { echo "FAIL: on with nothing open"; exit 1; }

fullscreen org.example.Notes
sleep 1
sync_is false || { echo "FAIL: on for a fullscreen app that is no game"; exit 1; }
over

fullscreen steam_app_620
poll_for 5 sync_is true || { echo "FAIL: a fullscreen game leaves the display at a fixed rate"; exit 1; }
run "$ANDROMEDA" msg workspace-switch:2 > /dev/null
poll_for 5 sync_is false || { echo "FAIL: stays on when the game is on another workspace"; exit 1; }
run "$ANDROMEDA" msg workspace-switch:1 > /dev/null
poll_for 5 sync_is true || { echo "FAIL: does not come back with the game"; exit 1; }
run "$ANDROMEDA" msg window-toggle-fullscreen > /dev/null
poll_for 5 sync_is false || { run "$ANDROMEDA" windows --json | jq -c ".[0]" >&2; echo "FAIL: on for a game in a window"; exit 1; }
over
echo "PASS"
