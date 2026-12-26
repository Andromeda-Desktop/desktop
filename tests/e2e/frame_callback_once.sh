#!/usr/bin/env bash
# A client that draws one frame per frame callback has every frame shown. Fails when the display drops frames of a
# window that follows its frame callbacks: the compositor then answers two callbacks in one refresh, the client draws
# two frames for it, and a video player that paces itself by the callbacks shows its frames unevenly.
# Writes result.txt to $OUT (default ./artifacts/frame-callback-once).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/frame-callback-once}
source "$(dirname "$0")/lib.sh"
CLIENT=$ROOT/compositor/build-debug/tests/game-client
boot_headless 1

rc=0
GAME_WINDOW=960x540 run "$CLIENT" 0 8 > "$OUT/game.log" 2>&1 || rc=$?
[[ $rc != 77 ]] || { echo "SKIP: $(cat "$OUT/game.log")"; exit 77; }
[[ $rc == 0 ]] || { echo "FAIL: client: $(cat "$OUT/game.log")"; tail -n 30 "$OUT/andromeda.log"; exit 1; }
line=$(tail -n 1 "$OUT/game.log")
echo "$line" | tee "$OUT/result.txt"
value() { sed -n "s/.*$1=\([0-9]*\).*/\1/p" <<< "$line"; }
shown=$(value shown)
dropped=$(value dropped)
# The first second is left out: seven seconds at 60 Hz are 420 frames.
((shown >= 300)) || { echo "FAIL: only $shown frames were shown"; exit 1; }
# A stall of the machine makes the client late for a refresh now and then; two callbacks per refresh drop every frame.
((dropped * 100 <= shown * 15)) || { echo "FAIL: $dropped of the window's frames were dropped for $shown shown"; exit 1; }
echo "PASS: $OUT/result.txt"
