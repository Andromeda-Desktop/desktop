#!/usr/bin/env bash
# Glass measures its backdrop again after a change behind it, and then no more: while a window beside it or the glass's
# own content keeps drawing, the measurement asks for no frames of its own. Nor does it while all of the backdrop keeps
# drawing, as a video or a live wallpaper does: their own frames are measured.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly GLASS_LOG="$ANDROMEDA_RUNTIME_DIR/glass.log"
readonly WINDOW_LOG="$ANDROMEDA_RUNTIME_DIR/window.log"
readonly BEHIND_LOG="$ANDROMEDA_RUNTIME_DIR/behind.log"
readonly REPAINTS=60

cat >> "$ANDROMEDA_CONFIG" <<'CONFIG'

[appearance]
scheme = "dark"
window_glass_tint = 0.5
[animation]
enabled = false
[appearance.blur]
enabled = true
[[window_rule]]
match.app_id = "^density-quiet$"
blur = true
blur_optimized = false
default_floating = true
default_position = { x = 60, y = 60, anchor = "top_left" }
[[window_rule]]
match.title = "^density-window$"
default_floating = true
default_position = { x = 800, y = 500, anchor = "top_left" }
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null

mkfifo "$ANDROMEDA_RUNTIME_DIR/window.fifo" "$ANDROMEDA_RUNTIME_DIR/behind.fifo" "$ANDROMEDA_RUNTIME_DIR/glass.fifo"
exec {window_fd}<> "$ANDROMEDA_RUNTIME_DIR/window.fifo" {behind_fd}<> "$ANDROMEDA_RUNTIME_DIR/behind.fifo"
exec {glass_fd}<> "$ANDROMEDA_RUNTIME_DIR/glass.fifo"
REPAINT_ON_STDIN=1 REPAINT_WITHOUT_FRAME=1 FILL_COLOR=0xFFFFFFFF "$ANDROMEDA_UNMAP_CLIENT" density-behind 1280 720 \
  <&"$behind_fd" > "$BEHIND_LOG" 2>&1 &
await_count 1
REPAINT_ON_STDIN=1 REPAINT_WITHOUT_FRAME=1 "$ANDROMEDA_UNMAP_CLIENT" density-window 200 100 <&"$window_fd" > "$WINDOW_LOG" 2>&1 &
await_count 2
env DSK_DENSITY=1 TRANSLUCENT_CONTENT=1 CHILD_ON_STDIN=1 "$ANDROMEDA_SUBSURFACE_CLIENT" density-quiet 400 300 \
  <&"$glass_fd" > "$GLASS_LOG" 2>&1 &
await_lines "$GLASS_LOG" "dsk-density 1.00" 1

commits() { "$ANDROMEDA" output-commits --json | jq -r '."HEADLESS-1" // .ok."HEADLESS-1"'; }
# drawn <fd> <command> <log> <reply>: the frames drawn for REPAINTS updates, after a change behind the glass, and how
# often that backdrop rested unmeasured: an update within 100 ms of the last measurement is not measured, and when no
# other follows for 100 ms, as on a busy machine, glass measures it with a frame of its own. 5 ms are for the way there.
drawn() {
  local before replies rests=0 now last= measured=0
  replies=$(grep -c "$4" "$3" || true)
  before=$(commits)
  for i in $(seq "$REPAINTS"); do
    ((i != 5)) || [[ $1 == "$behind_fd" ]] || echo G >&"$behind_fd"
    echo "$2" >&"$1"
    now=${EPOCHREALTIME/[.,]/}
    if [[ -n $last ]] && ((now - last >= 95000 && last > measured)); then
      rests=$((rests + 1)) measured=$((last + 100000))
    fi
    ((now - measured < 105000)) || measured=$now
    last=$now
    await_lines "$3" "$4" $((replies + i))
    sleep 0.03 # real time: glass measures its backdrop at most once in 100 ms
  done
  echo $(($(commits) - before)) "$rests"
}
read -r beside _ <<< "$(drawn "$window_fd" B "$WINDOW_LOG" repainted)"
read -r own _ <<< "$(drawn "$glass_fd" c "$GLASS_LOG" child-committed)"
read -r behind rests <<< "$(drawn "$behind_fd" B "$BEHIND_LOG" repainted)"
echo "$REPAINTS updates drew $beside frames beside the glass, $own in it, $behind behind it where the backdrop rested $rests times"
# The change behind the glass, its measurement, and the glass redrawn at its new density.
((beside <= REPAINTS + 4 && own <= REPAINTS + 4 && behind <= REPAINTS + rests + 4)) || exit 1
