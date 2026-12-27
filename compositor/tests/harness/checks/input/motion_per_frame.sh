#!/usr/bin/env bash
# A mouse that reports 1000 moves a second: the window under it hears of them once per frame and ends at the newest
# place; with a button held, or when it fills the screen as games do, it hears of every one.
set -euo pipefail
source "$(dirname "$0")/../../lib.sh"

readonly BTN_LEFT=272 MOVES=400
readonly POINTER="${ANDROMEDA_POINTER_CLIENT:-./build-debug/tests/pointer-client}"
readonly OBSERVER="${ANDROMEDA_SEAT_LOG_CLIENT:-./build-debug/tests/seat-log-client}"
readonly LOG="$ANDROMEDA_RUNTIME_DIR/motion.log"

cat >> "$ANDROMEDA_CONFIG" <<'EOF'

[animation]
enabled = false

[[window_rule]]
match.title = "^motion$"
default_floating = true
default_floating_size_px = { width = 900, height = 500 }
default_position = { x = 100, y = 100, anchor = "top_left" }
EOF
"$ANDROMEDA" msg config-reload > /dev/null

LOG_POINTER_INPUT=1 "$OBSERVER" motion > "$LOG" 2>&1 &
await_window motion
"$ANDROMEDA" settle > /dev/null

"$POINTER" 1280 720 move 300 360 relative 0 1
await_lines "$LOG" pointer-motion 1
motions() { events "$LOG" pointer-motion; }
last_x() { grep '^pointer-motion' "$LOG" | tail -n 1 | sed -n 's/.*x=\([0-9.]*\).*/\1/p'; }

moves=()
for ((i = 0; i < MOVES; i++)); do moves+=(relative 1 0); done
start_x=$(last_x)
before=$(motions)
start=$(date +%s%N)
"$POINTER" 1280 720 "${moves[@]}"
elapsed_ms=$((($(date +%s%N) - start) / 1000000))
end_x=$(jq -n "$start_x + $MOVES")
at_end() { jq -en "$(last_x) == $end_x" > /dev/null; }
if ! await_until 200 0.025 at_end; then
  echo "the window never heard the newest position, x=$end_x: $(tail -n 1 "$LOG")"
  exit 1
fi
heard=$(($(motions) - before))
allowed=$((elapsed_ms * 60 / 1000 + 5))
if ((heard > allowed)); then
  echo "$MOVES moves in $elapsed_ms ms reached the window $heard times, at most $allowed frames fit"
  exit 1
fi

back=()
for ((i = 0; i < 100; i++)); do back+=(relative -1 0); done
hears_all() { (($(motions) - before == 100)); }
await_all() {
  if ! await_until 200 0.025 hears_all; then
    echo "100 moves $1 reached the window $(($(motions) - before)) times"
    exit 1
  fi
}
before=$(motions)
"$POINTER" 1280 720 press "$BTN_LEFT" "${back[@]}" release "$BTN_LEFT"
await_all "with a button held"

# Another mouse presses the same button and lets go: the first one still holds it.
buttons=$(events "$LOG" pointer-button)
hold="$ANDROMEDA_RUNTIME_DIR/hold"
mkfifo "$hold"
"$POINTER" 1280 720 press "$BTN_LEFT" hold "${back[@]}" hold < "$hold" &
holder=$!
exec {held}<> "$hold"
await_lines "$LOG" pointer-button "$((buttons + 1))"
"$POINTER" 1280 720 press "$BTN_LEFT" release "$BTN_LEFT"
before=$(motions)
echo >&"$held"
await_all "while a second mouse clicked"
# That mouse goes away with its button down: the next moves count as moves without a button.
echo >&"$held"
exec {held}>&-
wait "$holder"
before=$(motions)
start=$(date +%s%N)
"$POINTER" 1280 720 "${moves[@]}"
elapsed_ms=$((($(date +%s%N) - start) / 1000000))
"$ANDROMEDA" settle > /dev/null
if (($(motions) - before > elapsed_ms * 60 / 1000 + 5)); then
  echo "after a mouse left with its button down, $MOVES moves reached the window $(($(motions) - before)) times"
  exit 1
fi

"$ANDROMEDA" msg window-toggle-fullscreen > /dev/null
await_field motion fullscreen true
"$ANDROMEDA" settle > /dev/null
before=$(motions)
"$POINTER" 1280 720 "${back[@]}"
await_all "over a window that fills the screen"

echo "$MOVES moves in $elapsed_ms ms reached the window $heard times, and all of them with a button held or in fullscreen"
