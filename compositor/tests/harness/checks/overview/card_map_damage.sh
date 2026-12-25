#!/usr/bin/env bash
# A window mapped while the overview is open gets its card laid out where it belongs, in every style: nothing is
# damaged at the origin of the output for it, where a card that is enabled before it is placed would first show.
# harness: frame-log
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

configure() {
  cat > "$ANDROMEDA_CONFIG" <<EOF
[layout]
mode = "floating"

[output."HEADLESS-1"]
workspaces = 3

[overview]
style = "$1"
background_blur = false

[animation]
enabled = false
EOF
  "$ANDROMEDA" msg config-reload > /dev/null
  "$ANDROMEDA" settle > /dev/null
}

idle_frames() {
  "$ANDROMEDA" clock-freeze > /dev/null
  for _ in $(seq 5); do "$ANDROMEDA" clock-advance 16 > /dev/null; done
  "$ANDROMEDA" clock-resume > /dev/null
}
now() { python3 -I -c 'import time; print(time.monotonic_ns())'; }

# Columns: 16 damaged pixels, 17 the damage's left edge. Work done outside a frame build counts on the last frame that
# started before it.
leftmost_since() {
  awk -v t0="$1" '
    $2 == "HEADLESS-1" { start[++n] = $1; px[n] = $16; left[n] = $17 }
    END {
      first = 1
      for (i = 1; i <= n; i++) if (start[i] <= t0) first = i
      min = -1
      for (i = first; i <= n; i++) {
        if (px[i] > 0) {
          frames++
          if (min < 0 || left[i] < min) min = left[i]
        }
      }
      print frames + 0, min
    }' "$ANDROMEDA_FRAME_LOG"
}

"$ANDROMEDA" msg workspace-switch:2 > /dev/null
readonly PAINTER="$ANDROMEDA_RUNTIME_DIR/painter"
mkfifo "$PAINTER.fifo"
exec {painter_fd}<> "$PAINTER.fifo"
REPAINT_ON_STDIN=1 "$ANDROMEDA_UNMAP_CLIENT" painter 600 400 < "$PAINTER.fifo" > "$PAINTER.log" 2>&1 &
await_count 1
painted=0
# A frame repaints what its buffer missed since it was last on screen: four commits give every buffer the open overview.
fresh_buffers() {
  for _ in $(seq 4); do
    echo B >&"$painter_fd"
    painted=$((painted + 1))
    await_lines "$PAINTER.log" repainted "$painted"
    "$ANDROMEDA" settle > /dev/null
  done
}
count=1
for style in spaces taskview strip deck; do
  configure "$style"
  "$ANDROMEDA" msg overview-open > /dev/null
  "$ANDROMEDA" settle > /dev/null
  fresh_buffers
  idle_frames
  t0=$(now)
  count=$((count + 1))
  FILL_COLOR=0xFF4040E0 "$ANDROMEDA_UNMAP_CLIENT" "map-damage-$count" 600 400 > /dev/null 2>&1 &
  await_count "$count"
  "$ANDROMEDA" settle > /dev/null
  idle_frames
  read -r frames leftmost < <(leftmost_since "$t0")
  ((frames > 0)) || { echo "$style: mapping a window damaged nothing"; exit 1; }
  ((leftmost > 0)) || { echo "$style: mapping a window damaged the output's origin ($frames frames damaged)"; exit 1; }
  echo "$style: $frames frames damaged, leftmost x=$leftmost"
  "$ANDROMEDA" msg overview-close > /dev/null
  "$ANDROMEDA" settle > /dev/null
done
