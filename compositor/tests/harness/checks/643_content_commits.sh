#!/usr/bin/env bash
# A window that only draws new pixels does not have its frame laid out again: over many frames the count stays,
# floating, tiled, and beside a neighbour. The neighbour's opening, which takes the focus, lays it out again.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly CLIENT="${ANDROMEDA_BACKGROUND_CLIENT:-./build-debug/tests/background-client}"
readonly NEIGHBOUR="${ANDROMEDA_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"
readonly LOG="$ANDROMEDA_RUNTIME_DIR/drawing.log"
readonly FRAMES=60

FILL_CONFIGURE=1 "$CLIENT" drawing > "$LOG" 2>&1 &
await_events "$LOG" mapped 1 "the drawing window"

count() { "$ANDROMEDA" window-commits --json | jq -r "(.ok // .).drawing.$1"; }

draws_only() {
  "$ANDROMEDA" settle
  local frames presentations
  frames=$(count frames)
  presentations=$(count presentations)
  await_events "$LOG" frame "$(($(events "$LOG" frame) + FRAMES))" "$FRAMES more frames"
  local drawn=$(($(count frames) - frames)) laid=$(($(count presentations) - presentations))
  if ((drawn < FRAMES / 2 || laid != 0)); then
    echo "$1: $drawn frames laid the window's frame out $laid times"
    exit 1
  fi
}

"$ANDROMEDA" msg window-toggle-floating > /dev/null
draws_only floating
"$ANDROMEDA" msg window-toggle-floating > /dev/null
draws_only tiled

before=$(count presentations)
"$NEIGHBOUR" neighbour > "$ANDROMEDA_RUNTIME_DIR/neighbour.log" 2>&1 &
await_events "$ANDROMEDA_RUNTIME_DIR/neighbour.log" mapped 1 "the neighbour"
"$ANDROMEDA" settle
if (($(count presentations) <= before)); then
  echo "a neighbour's opening did not lay the frame out again"
  exit 1
fi
draws_only "beside a neighbour"
echo "a window that only draws keeps its frame: floating, tiled and beside a neighbour"
