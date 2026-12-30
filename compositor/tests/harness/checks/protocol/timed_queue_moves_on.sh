#!/usr/bin/env bash
# harness: outputs=1
# A window that presents as Mesa does for Vulkan, each frame timed and behind a barrier, keeps presenting whatever
# happens to its output while frames wait: a mode change, a dark panel, a disable, a long stall, a failed frame,
# fullscreen, another workspace. A frame that is never let go of would leave it standing for good.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly CLIENT="${ANDROMEDA_SURFACE_PROTOCOLS_CLIENT:-./build-debug/tests/surface-protocols-client}"
readonly OUTPUT_MANAGEMENT=${ANDROMEDA_OUTPUT_MANAGEMENT_CLIENT:-./build-debug/tests/output-management-client}
readonly LOG="$ANDROMEDA_RUNTIME_DIR/timed-queue.log"
readonly BASELINE="$(< "$ANDROMEDA_CONFIG")"

moves_on() {
  await_events "$LOG" queued $(($(events "$LOG" queued) + 3)) "the timed window after $1" || exit 1
}

width() { "$ANDROMEDA" outputs --json | jq -r '.[] | select(.name == "eDP-9") | .modes[] | select(.current) | .width'; }

"$ANDROMEDA" headless-refresh on > /dev/null
"$ANDROMEDA" output-create eDP-9 > /dev/null
"$ANDROMEDA" msg workspace-switch:1/eDP-9 > /dev/null
"$CLIENT" timed-queue > "$LOG" 2>&1 &
await_events "$LOG" mapped 1 "the timed window"
moves_on "it mapped"

for size in 1600x900 1280x720; do
  printf '%s\n[output.eDP-9]\nmode = "%s"\n' "$BASELINE" "$size" > "$ANDROMEDA_CONFIG"
  is_wide() { [[ $(width) == "${size%x*}" ]]; }
  await_until 100 0.05 is_wide || { echo "eDP-9 is $(width) wide, not in mode $size"; exit 1; }
  moves_on "the mode changed to $size"
  "$ANDROMEDA" lid-test closed > /dev/null
  sleep 0.3
  "$ANDROMEDA" lid-test open > /dev/null
  moves_on "the panel was dark in $size"
  "$ANDROMEDA" stall-frame 150 > /dev/null
  moves_on "a frame that took 150 ms in $size"
  failed=$(grep -c "a frame commit fails as the harness asked" "$ANDROMEDA_LOG") || true
  "$ANDROMEDA" output-fail-next-commit frame > /dev/null
  moves_on "a frame that failed in $size"
  if (($(grep -c "a frame commit fails as the harness asked" "$ANDROMEDA_LOG" || true) != failed + 1)); then
    echo "no frame failed in $size"
    exit 1
  fi
  "$ANDROMEDA" msg window-toggle-fullscreen > /dev/null
  moves_on "fullscreen in $size"
  "$ANDROMEDA" msg window-toggle-fullscreen > /dev/null
  "$ANDROMEDA" msg workspace-switch:2 > /dev/null
  "$ANDROMEDA" msg workspace-switch:1 > /dev/null
  moves_on "another workspace and back in $size"
  "$OUTPUT_MANAGEMENT" apply disable eDP-9 > /dev/null
  moves_on "eDP-9 was disabled in $size"
  "$OUTPUT_MANAGEMENT" apply enable eDP-9 1920 0 > /dev/null
  moves_on "eDP-9 came back in $size"
done
echo "a timed queue moved on after every change of its output"
