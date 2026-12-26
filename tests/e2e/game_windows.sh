#!/usr/bin/env bash
# Which windows Andromeda takes for games: the client's own word, the launch environment, the window class, the app's
# category and the `game` window rule, which has the last word. `windows --json` reports it as `game`.
# Writes result.txt to $OUT (default ./artifacts/game-windows).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/game-windows}
source "$(dirname "$0")/lib.sh"
CLIENT=$ROOT/compositor/build-debug/tests/unmap-client
boot_headless 1
: > "$OUT/result.txt"

# expect NAME WANT [VAR=VALUE]...: maps a window with that environment and reads its `game`.
expect() {
  local name=$1 want=$2 got="" pid
  shift 2
  spawn env "$@" "$CLIENT" "$name" > "$OUT/$name.log" 2>&1
  pid=$!
  game_of() { run "$ANDROMEDA" windows --json | jq -r ".[] | select(.title == \"$name\") | .game"; }
  answered() { got=$(game_of); [[ -n $got ]]; }
  poll_for 5 answered || { echo "FAIL: $name never mapped: $(cat "$OUT/$name.log")"; exit 1; }
  kill "$pid"
  wait "$pid" 2> /dev/null || true
  [[ $got == "$want" ]] || { echo "FAIL: $name: game is $got, want $want"; exit 1; }
  echo "$name: game=$got" | tee -a "$OUT/result.txt"
}

expect plain false APP_ID=org.example.Notes
expect proton-class true APP_ID=steam_app_620
expect content-type true APP_ID=org.example.Notes CONTENT_TYPE=game
expect native-from-steam true APP_ID=hl2_linux SteamAppId=440
expect steam-tool false APP_ID=org.example.Tool SteamAppId=0
expect big-picture false APP_ID=steam SteamAppId=440
printf '\n[[window_rule]]\nmatch.app_id = "^steam_app_620$"\ngame = false\n\n[[window_rule]]\nmatch.app_id = "^my-game$"\ngame = true\n' \
  >> "$RUNTIME/andromeda.toml"
run "$ANDROMEDA" msg config-reload > /dev/null
expect rule-says-no false APP_ID=steam_app_620
expect rule-says-yes true APP_ID=my-game
echo "PASS: $OUT/result.txt"
