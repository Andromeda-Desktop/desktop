#!/usr/bin/env bash
# Glass follows a thin change behind it that reaches points it measures, and does not redraw for one that
# reaches none.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly GLASS_LOG="$ANDROMEDA_RUNTIME_DIR/glass.log"

cat >> "$ANDROMEDA_CONFIG" <<'CONFIG'

[output.HEADLESS-1]
mode = "2560x1440@60"
[appearance]
scheme = "dark"
window_glass_tint = 0.5
[animation]
enabled = false
[appearance.blur]
enabled = true
[[window_rule]]
match.app_id = "^density-glass$"
blur = true
blur_optimized = false
default_floating = true
default_position = { x = 40, y = 10, anchor = "top_left" }
[[window_rule]]
match.title = "^density-beside$"
default_floating = true
default_position = { x = 620, y = 690, anchor = "top_left" }
[[window_rule]]
match.title = "^density-at$"
default_floating = true
default_position = { x = 320, y = 350, anchor = "top_left" }
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null

window() { # TITLE COLOR W H: opens a window whose colour changes with each line sent to its pipe
  mkfifo "$ANDROMEDA_RUNTIME_DIR/$1.fifo"
  exec {window_fd}<> "$ANDROMEDA_RUNTIME_DIR/$1.fifo"
  FILL_COLOR=$2 REPAINT_ON_STDIN=1 REPAINT_WITHOUT_FRAME=1 "$ANDROMEDA_UNMAP_CLIENT" "$1" "$3" "$4" \
    <&"$window_fd" > "$ANDROMEDA_RUNTIME_DIR/$1.log" 2>&1 &
}
FILL_COLOR=0xFF787878 "$ANDROMEDA_UNMAP_CLIENT" density-behind 2560 1440 > /dev/null 2>&1 &
await_count 1
window density-beside 0xFFFFFFFF 30 30
readonly BESIDE_FD=$window_fd
await_count 2
window density-at 0xFFFFFFFF 1240 20
readonly AT_FD=$window_fd
await_count 3
# 2400x1400 at 40,10 measures at x 340, 940, 1540, 2140 and y 360, 1060.
env DSK_DENSITY=1 TRANSLUCENT_CONTENT=1 "$ANDROMEDA_SUBSURFACE_CLIENT" density-glass 2400 1400 > "$GLASS_LOG" 2>&1 &
await_lines "$GLASS_LOG" "dsk-density" 1
sleep 1.2 # real time: the glass asks for one more measurement within a second of a change
measured() { grep -c "dsk-density" "$GLASS_LOG" || true; }

commits() { "$ANDROMEDA" output-commits --json | jq -r '."HEADLESS-1" // .ok."HEADLESS-1"'; }

before=$(commits)
echo B >&"$BESIDE_FD"
await_lines "$ANDROMEDA_RUNTIME_DIR/density-beside.log" repainted 1
sleep 1.3 # real time: as above
beside=$(($(commits) - before))
echo "a spot beside the points drew $beside frames"
((beside == 1)) || exit 1

readonly OPEN=$(measured)
echo B >&"$AT_FD"
if ! await_lines "$GLASS_LOG" "dsk-density" $((OPEN + 1)); then
  echo "a thin window over three points that the glass measures left its density at $(tail -n 1 "$GLASS_LOG")"
  exit 1
fi
