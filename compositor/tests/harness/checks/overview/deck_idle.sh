#!/usr/bin/env bash
# A settled Deck renders no frames, and a commit from a window on one desktop damages only that desktop's card: the
# card is baked again once and its perspective node alone repaints.
# harness: frame-log
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

cat >> "$ANDROMEDA_CONFIG" <<'EOF'

[output."HEADLESS-1"]
workspaces = 3

[overview]
style = "deck"
background_blur = false

[animation]
enabled = false
EOF
"$ANDROMEDA" msg config-reload > /dev/null
"$ANDROMEDA" settle > /dev/null

FILL_COLOR=0xFFE04040 "$ANDROMEDA_UNMAP_CLIENT" deck-1 700 450 > /dev/null 2>&1 &
await_count 1
"$ANDROMEDA" msg workspace-switch:2 > /dev/null
FILL_COLOR=0xFF40A040 "$ANDROMEDA_UNMAP_CLIENT" deck-2 700 450 > /dev/null 2>&1 &
await_count 2
"$ANDROMEDA" msg workspace-switch:3 > /dev/null
mkfifo "$ANDROMEDA_RUNTIME_DIR/deck3.fifo"
exec {deck3_fd}<> "$ANDROMEDA_RUNTIME_DIR/deck3.fifo"
REPAINT_ON_STDIN=1 FILL_COLOR=0xFF4060E0 "$ANDROMEDA_UNMAP_CLIENT" deck-3 700 450 \
  < "$ANDROMEDA_RUNTIME_DIR/deck3.fifo" > "$ANDROMEDA_RUNTIME_DIR/deck3.log" 2>&1 &
await_count 3
"$ANDROMEDA" msg workspace-switch:2 > /dev/null
"$ANDROMEDA" settle > /dev/null
"$ANDROMEDA" msg overview-open > /dev/null
"$ANDROMEDA" settle > /dev/null

commits() { "$ANDROMEDA" output-commits --json | jq -r '."HEADLESS-1" // .ok."HEADLESS-1"'; }
before=$(commits)
sleep 3 # real time: a settled overview must stay silent for this long
idle=$(($(commits) - before))
((idle == 0)) || { echo "a settled Deck committed $idle times in 3 s"; exit 1; }

# Desktop 3's card is the right neighbour of the current one (right of x=915 on 1280 px, its shadow a little wider);
# a commit there may not damage the centre card or anything left of it. The frame log trails by its ring depth, so
# the commits repeat until the frames of the first ones are written.
readonly RIGHT_CARD_BOUND=800
readonly REPAINTS=8
repainted=0
repaint() {
  for _ in $(seq "$1"); do
    echo B >&"$deck3_fd"
    repainted=$((repainted + 1))
    await_lines "$ANDROMEDA_RUNTIME_DIR/deck3.log" repainted "$repainted"
    "$ANDROMEDA" settle > /dev/null
  done
}
# A frame repaints what its buffer missed since it was last on screen: the first commits give every buffer the Deck.
repaint 4
t0=$(python3 -I -c 'import time; print(time.monotonic_ns())')
repaint "$REPAINTS"
read -r frames left < <(awk -v t0="$t0" '$2 == "HEADLESS-1" && $1 > t0 && $16 > 0 { n++; if (n == 1 || $17 < min) min = $17 } END { print n + 0, min + 0 }' "$ANDROMEDA_FRAME_LOG")
((frames >= 3)) || { echo "only $frames frames logged for $REPAINTS commits in desktop 3"; exit 1; }
((left > RIGHT_CARD_BOUND)) || { echo "the commits in desktop 3 damaged from x=$left, into the centre card"; exit 1; }
echo "idle: 0 commits in 3 s; $REPAINTS desktop 3 commits drew $frames logged frames, damage from x=$left"

# Slots follow the deck's life: a window closing inside it, the overview closing and reopening, and the style
# changing under it each leave the compositor serving requests.
"$ANDROMEDA" msg overview-close > /dev/null
"$ANDROMEDA" settle > /dev/null
"$ANDROMEDA" msg overview-open > /dev/null
"$ANDROMEDA" msg workspace-switch:3 > /dev/null
"$ANDROMEDA" settle > /dev/null
"$ANDROMEDA" msg window-close > /dev/null
await_count 2
"$ANDROMEDA" settle > /dev/null
sed -i 's/^style = "deck"/style = "spaces"/' "$ANDROMEDA_CONFIG"
"$ANDROMEDA" msg config-reload > /dev/null
"$ANDROMEDA" settle > /dev/null
"$ANDROMEDA" msg overview-close > /dev/null
"$ANDROMEDA" settle > /dev/null
[[ $("$ANDROMEDA" windows --json | jq length) -eq 2 ]] || { echo "the windows changed during the Deck's lifecycle"; exit 1; }
echo "deck lifecycle: close, reopen, window close and style change survived"
