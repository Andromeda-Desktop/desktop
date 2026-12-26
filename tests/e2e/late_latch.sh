#!/usr/bin/env bash
# How old a fullscreen game's frame is when the display shows it, with the late latch (compositor/src/output/late_latch.h)
# off and on, on a simulated display with a real vblank (vkms). Fails when:
#   - the latch does not make the frames of a game without a frame limit at least 5 ms fresher at 60 Hz,
#   - it loses frames,
#   - it holds a game that follows the display.
# Needs VKMS_CARD=/dev/dri/cardN (tools/ubuntu-e2e.sh sets it) and /dev/udmabuf; skips without them.
# Writes result.txt to $OUT (default ./artifacts/late-latch).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/late-latch}
source "$(dirname "$0")/lib.sh"
[[ -n ${VKMS_CARD:-} && -w ${VKMS_CARD:-} && -w /dev/udmabuf ]] || { echo "SKIP: no vkms card or udmabuf"; exit 77; }
CLIENT=$ROOT/compositor/build-debug/tests/game-client
mkdir -p "$OUT"
: > "$OUT/result.txt"
export LIBSEAT_BACKEND=noop

# measure LATCH FPS: starts a compositor on the simulated display and runs the game for 10 s; sets $line and $latch.
measure() {
  local log=$OUT/andromeda-$1-$2.log runtime
  runtime=$(mktemp -d /tmp/dsk.XXXX)
  printf '[animation]\nenabled = false\n' > "$runtime/andromeda.toml"
  headless_compositor "$runtime" 0 "$runtime/andromeda.toml" WLR_BACKENDS=drm "WLR_DRM_DEVICES=$VKMS_CARD" \
    "ANDROMEDA_LATE_LATCH=$1" WLR_RENDERER_FORCE_SOFTWARE=1 > "$log" 2>&1 &
  local compositor=$!
  wait_compositor "$compositor" "$runtime/andromeda-wayland-0.sock" 15 || { echo "FAIL: no compositor"; tail -n 60 "$log"; exit 1; }
  local rc=0
  env XDG_RUNTIME_DIR="$runtime" WAYLAND_DISPLAY=wayland-0 "$CLIENT" "$2" 10 > "$OUT/game-$1-$2.log" 2>&1 &
  local game=$!
  sleep 8
  latch=$(env XDG_RUNTIME_DIR="$runtime" ANDROMEDA_SOCKET="$runtime/andromeda-wayland-0.sock" "$ANDROMEDA" outputs --json |
    jq -c '.[0] | {refresh: (.modes[] | select(.current) | .refresh_mhz), scanout: .direct_scanout.active, reason: .direct_scanout.reason, late: .direct_scanout.late_latch}')
  wait "$game" || rc=$?
  kill "$compositor"; wait "$compositor" 2> /dev/null || true
  rm -rf "$runtime"
  [[ $rc != 77 ]] || { echo "SKIP: $(cat "$OUT/game-$1-$2.log")"; exit 77; }
  [[ $rc == 0 ]] || { echo "FAIL: game: $(cat "$OUT/game-$1-$2.log")"; tail -n 40 "$log"; exit 1; }
  line=$(tail -n 1 "$OUT/game-$1-$2.log")
  echo "latch=$1 fps=$2 $line $latch" | tee -a "$OUT/result.txt"
}
value() { sed -n "s/.*$1=\([0-9.]*\).*/\1/p" <<< "$line"; }

for fps in 144 300; do
  measure 0 "$fps"; off=$(value age_mean); shown_off=$(value shown)
  measure 1 "$fps"; on=$(value age_mean); shown_on=$(value shown)
  python3 -c "import sys; sys.exit(0 if $off - $on >= 5 else 1)" || { echo "FAIL: at $fps fps $off ms became $on ms"; exit 1; }
  ((shown_on * 100 >= shown_off * 98)) || { echo "FAIL: at $fps fps $shown_off shown frames became $shown_on"; exit 1; }
done
measure 1 0
[[ $(jq .late.active <<< "$latch") == false ]] || { echo "FAIL: a game that follows the display was held: $latch"; exit 1; }
echo "PASS: $OUT/result.txt"
