#!/usr/bin/env bash
# A tile that shrinks keeps its last frame on screen until the slide ends, and an explicitly synchronized client gets
# that frame's buffer back only then. Chromium draws its next frame into whatever buffer was released.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"
if [[ ${WLR_RENDERER_FORCE_SOFTWARE:-} == 1 ]]; then
  echo "SKIP: needs explicit sync, which only a GPU device offers"
  exit 0
fi

readonly LOG="$ANDROMEDA_RUNTIME_DIR/syncobj-resize.log"
printf '\n[layout]\nmode = "dwindle"\n' >> "$ANDROMEDA_CONFIG"
"$ANDROMEDA" msg config-reload > /dev/null

"$ANDROMEDA_SYNCOBJ_CLIENT" resize > "$LOG" 2>&1 &
client=$!
await_lines "$LOG" mapped 1 0.025
"$ANDROMEDA" clock-freeze > /dev/null
"$ANDROMEDA" clock-advance 3000 > /dev/null
"$ANDROMEDA_UNMAP_CLIENT" side 640 720 > "$ANDROMEDA_RUNTIME_DIR/side.log" 2>&1 &
await_window side
await_lines "$LOG" replaced 1 0.025
"$ANDROMEDA" clock-advance 16 > /dev/null
await_lines "$LOG" held 1 0.025
"$ANDROMEDA" clock-advance 3000 > /dev/null
if ! wait "$client"; then
  cat "$LOG"
  exit 1
fi
echo "the frame held over a resize keeps its buffer until the slide ends"
