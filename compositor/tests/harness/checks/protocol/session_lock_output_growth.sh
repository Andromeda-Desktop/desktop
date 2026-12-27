#!/usr/bin/env bash
# harness: outputs=1
# The lock's blank covers the whole display also after the display grows while the session is locked and no lock client
# draws: a pixel that only the new size has shows the blank, not the window that now reaches there. Captures are black
# while locked, so the check reads what the display gets.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly LOCK_CLIENT="${ANDROMEDA_LOCK_CLIENT:-./build-debug/tests/lock-client}"
readonly LOCK_LOG="$ANDROMEDA_RUNTIME_DIR/lock-client.log"
readonly BLANK="32 64 96"
readonly WINDOW="0 255 0"

cat >> "$ANDROMEDA_CONFIG" <<'CONFIG'

[colors]
backdrop = "#204060FF"

[output.HEADLESS-1]
mode = "960x540"
scale = 1.0
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null
foot --config=/dev/null sh -c 'printf "\033]11;#00ff00\033\\\\"; sleep 60' > /dev/null 2>&1 &
await_count 1
"$ANDROMEDA" msg window-toggle-fullscreen > /dev/null

shown() { "$ANDROMEDA" display-pixel "HEADLESS-1 $1 $2" --json | jq -r '(.ok // .).rgb | join(" ")'; }
shows() {
  "$ANDROMEDA" settle > /dev/null
  [[ $(shown "$1" "$2") == "$3" ]]
}
await_until 100 0.05 shows 900 500 "$WINDOW" || { echo "the window does not fill the display: $(shown 900 500)"; exit 1; }

"$LOCK_CLIENT" > "$LOCK_LOG" 2>&1 < <(sleep 60) &
lock_pid=$!
await_events "$LOCK_LOG" locked 1 "the lock"
kill -KILL "$lock_pid"
await_until 100 0.05 shows 900 500 "$BLANK" || { echo "the blank does not cover the display: $(shown 900 500)"; exit 1; }

sed -i 's/mode = "960x540"/mode = "1600x900"/' "$ANDROMEDA_CONFIG"
"$ANDROMEDA" msg config-reload > /dev/null
grown() { "$ANDROMEDA" outputs --json | grep -q 1600; }
await_until 100 0.05 grown || { echo "the display kept its size"; exit 1; }
for _ in $(seq 5); do
  "$ANDROMEDA" settle > /dev/null
  got=$(shown 1500 850)
  if [[ $got != "$BLANK" ]]; then
    echo "a display that grew while locked shows $got, expected the blank ($BLANK)"
    exit 1
  fi
done
echo "the blank grew with the display"
