#!/usr/bin/env bash
# Glass follows a backdrop of which only a part changes: a window under half of it repaints without end and the glass
# measures it within a second or so; the last repaint before a rest counts too.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly GLASS_LOG="$ANDROMEDA_RUNTIME_DIR/glass.log"
readonly WINDOW_LOG="$ANDROMEDA_RUNTIME_DIR/window.log"

cat >> "$ANDROMEDA_CONFIG" <<'CONFIG'

[appearance]
scheme = "dark"
window_glass_tint = 0.5
[animation]
enabled = false
[appearance.blur]
enabled = true
[[window_rule]]
match.app_id = "^density-part$"
blur = true
blur_optimized = false
default_floating = true
default_position = { x = 200, y = 200, anchor = "top_left" }
[[window_rule]]
match.title = "^density-window$"
default_floating = true
default_position = { x = 100, y = 100, anchor = "top_left" }
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null

mkfifo "$ANDROMEDA_RUNTIME_DIR/window.fifo"
exec {window_fd}<> "$ANDROMEDA_RUNTIME_DIR/window.fifo"
FILL_COLOR=0xFF787878 "$ANDROMEDA_UNMAP_CLIENT" density-behind 1280 720 > /dev/null 2>&1 &
await_count 1
FILL_COLOR=0xFFFFFFFF REPAINT_ON_STDIN=1 REPAINT_WITHOUT_FRAME=1 "$ANDROMEDA_UNMAP_CLIENT" density-window 300 500 \
  <&"$window_fd" > "$WINDOW_LOG" 2>&1 &
await_count 2
env DSK_DENSITY=1 TRANSLUCENT_CONTENT=1 "$ANDROMEDA_SUBSURFACE_CLIENT" density-part 400 300 > "$GLASS_LOG" 2>&1 &
await_lines "$GLASS_LOG" "dsk-density" 1
sleep 0.3 # real time: glass measures its backdrop at most once in 100 ms
measured() { grep -c "dsk-density" "$GLASS_LOG" || true; }

readonly OPEN=$(measured)
for i in $(seq 50); do
  echo B >&"$window_fd"
  await_lines "$WINDOW_LOG" repainted "$i"
  sleep 0.03 # real time: a window that keeps drawing
done
readonly BUSY=$(measured)
echo "measured $OPEN times when it opened, $BUSY after 1.5 s of repaints"
if ((BUSY <= OPEN)); then
  echo "a darker window under half of the glass left its density at $(tail -n 1 "$GLASS_LOG") while it repainted"
  exit 1
fi
echo G >&"$window_fd"
if ! await_lines "$GLASS_LOG" "dsk-density" $((BUSY + 1)); then
  echo "the last repaint left the density at $(tail -n 1 "$GLASS_LOG")"
  exit 1
fi
