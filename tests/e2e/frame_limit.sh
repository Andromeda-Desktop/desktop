#!/usr/bin/env bash
# The frame rate and the frame limit of a game (docs: compositor/docs/user/window-rules.md, "Frame limit"), for a game
# that draws as fast as it can and for one with V-Sync. Fails when:
#   - `frame-rates` does not say how fast the game draws,
#   - a limit from the action or from a window rule is not kept to within 2 frames a second,
#   - a limit makes slow frames: the 1% low falls more than a fifth under it,
#   - a limited game goes on drawing on a workspace nobody sees, or does not go on when it is shown again,
#   - the game does not go back to its own rate once the limit is off.
# Writes result.txt to $OUT (default ./artifacts/frame-limit).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/frame-limit}
source "$(dirname "$0")/lib.sh"
CLIENT=$ROOT/compositor/build-debug/tests/game-client
boot_headless 1
: > "$OUT/result.txt"
printf '\n[[window_rule]]\nmatch.app_id = "^game-client$"\ngame = true\n' >> "$RUNTIME/andromeda.toml"
run "$ANDROMEDA" msg config-reload > /dev/null

game() { run "$ANDROMEDA" frame-rates --json | jq -c '.[] | select(.app_id == "game-client")'; }
# rate WANT BY WHAT: the rate is WANT, give or take BY. The rate counts the last second, and the low one the last ten.
rate() {
  local want=$1 by=$2 what=$3 now=""
  about() { now=$(game); [[ -n $now ]] && jq -e --argjson w "$want" --argjson b "$by" '.frame_rate != null and (.frame_rate - $w | fabs) <= $b' <<< "$now" > /dev/null; }
  poll_for 8 about || { echo "FAIL: $what: want $want, got $now"; exit 1; }
  echo "$what: $(jq -c '{frame_rate, frame_rate_low, frame_limit}' <<< "$now")" | tee -a "$OUT/result.txt"
}
steady() { # LIMIT: after ten seconds of the limit alone
  sleep 10.5
  local low
  low=$(game | jq '.frame_rate_low')
  echo "  1% low at $1: $low" | tee -a "$OUT/result.txt"
  jq -en --argjson low "$low" --argjson want "$1" '$low >= $want * 0.8' > /dev/null || { echo "FAIL: a limit of $1 has a 1% low of $low"; exit 1; }
}
play() { # FPS
  spawn "$CLIENT" "$1" 90 > "$OUT/game-$1.log" 2>&1
  player=$!
  drawing() { [[ $(game | jq '.frame_rate // 0 | . > 5') == true ]]; }
  poll_for 8 drawing || { kill -0 "$player" 2> /dev/null || { [[ $(cat "$OUT/game-$1.log") != skip* ]] || { echo "SKIP: $(cat "$OUT/game-$1.log")"; exit 77; }; }; echo "FAIL: the game draws nothing: $(game)"; exit 1; }
}
over() { kill "$player"; wait "$player" 2> /dev/null || true; }
limit() { run "$ANDROMEDA" msg "window-frame-limit:$1" > /dev/null; }

play 200
rate 200 8 "a game without a limit"
limit 60
rate 60 2 "limited to 60"
steady 60
limit 45
rate 45 2 "limited to 45, which fits no refresh"
limit off
rate 200 8 "the limit is off"
over

play 0
sleep 2
free=$(game | jq '.frame_rate')
limit 30
rate 30 2 "V-Sync, limited to 30"
steady 30
run "$ANDROMEDA" msg workspace-switch:2 > /dev/null
# A window that cannot be told it is hidden still gets ten callbacks a second (kBackgroundFrameIntervalMs).
rate 5 6 "limited to 30 on a hidden workspace"
run "$ANDROMEDA" msg workspace-switch:1 > /dev/null
rate 30 2 "shown again"
printf '\n[[window_rule]]\nmatch.app_id = "^game-client$"\nframe_limit = 20\n' >> "$RUNTIME/andromeda.toml"
run "$ANDROMEDA" msg config-reload > /dev/null
rate 30 2 "one set for the window goes before the rule"
limit rule
rate 20 2 "the rule's limit"
limit off
rate "$free" 5 "V-Sync alone"
over
echo "PASS: $OUT/result.txt"
