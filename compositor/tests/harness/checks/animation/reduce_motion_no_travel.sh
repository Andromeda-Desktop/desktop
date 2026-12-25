#!/usr/bin/env bash
# Reduce motion (rulebook 7.8): a window that opens or closes, a popup, a snap, a workspace change and the scratchpad
# fade or jump. No frame draws them between the old and the new place or at another size, also when the config names
# effect shaders that would move them.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly BLUE='b > 0.15 && r < 0.1 && g < 0.1'
# The popup is EEAA33 over a 5577AA window: red passes blue from about a third of the way in.
readonly POPUP='r > b && g > 0.45'
readonly FRAMES=8 STEP_MS=64
readonly IMAGE="$ANDROMEDA_RUNTIME_DIR/no-travel.png"
readonly FIFO="$ANDROMEDA_RUNTIME_DIR/no-travel.fifo"
readonly CLIENT_LOG="$ANDROMEDA_RUNTIME_DIR/no-travel-popup.log"

cat > "$ANDROMEDA_RUNTIME_DIR/slide.glsl" <<'GLSL'
vec4 animation(vec2 uv) {
    return andromeda_sample(uv - vec2(0.4 * (1.0 - andromeda_clamped_progress), 0.0));
}
GLSL

cat >> "$ANDROMEDA_CONFIG" <<'CONFIG'
[appearance]
reduce_motion = true
border_width = 0
outer_border_width = 0

[appearance.shadow]
enabled = false

[colors]
backdrop = "#000000FF"

[layout]
mode = "floating"

[animation]
enabled = true
duration_ms = 500

[effects.preset.windows_in_slide]
kind = "animation"
shader = "slide.glsl"
[effects.preset.windows_out_slide]
kind = "animation"
shader = "slide.glsl"
[effects.preset.windows_move_slide]
kind = "animation"
shader = "slide.glsl"

[animation.windows_in]
effect = "windows_in_slide"
[animation.windows_out]
effect = "windows_out_slide"
[animation.windows_move]
effect = "windows_move_slide"
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null

# bbox <predicate>: the matching box in output px, "0 0 0 0" without one.
bbox() {
  local x y w h
  grim -l 0 "$IMAGE"
  read -r x y w h < <("$ANDROMEDA_PIXEL_PROBE" "$IMAGE" blob "$1")
  ((w > 0)) && echo "$x $y $w $h" || echo "0 0 0 0"
}

same() {
  local -a a b
  read -ra a <<< "$1"
  read -ra b <<< "$2"
  local i
  for i in 0 1 2 3; do
    ((a[i] - b[i] <= 2 && b[i] - a[i] <= 2)) || return 1
  done
}

# scene <label> <predicate> <command>...: runs the command on a frozen clock and samples the frames it takes. Each one
# must show nothing, what showed before, or what shows once it is over.
scene() {
  local label=$1 predicate=$2 start end i
  shift 2
  "$ANDROMEDA" settle > /dev/null
  start=$(bbox "$predicate")
  "$ANDROMEDA" clock-freeze > /dev/null
  "$@"
  local -a boxes=()
  for _ in $(seq "$FRAMES"); do
    "$ANDROMEDA" clock-advance "$STEP_MS" > /dev/null
    boxes+=("$(bbox "$predicate")")
  done
  "$ANDROMEDA" clock-resume > /dev/null
  "$ANDROMEDA" settle > /dev/null
  end=$(bbox "$predicate")
  if same "$start" "$end"; then
    echo "$label: nothing changed ($start)"
    exit 1
  fi
  for i in "${!boxes[@]}"; do
    if ! same "${boxes[$i]}" "0 0 0 0" && ! same "${boxes[$i]}" "$start" && ! same "${boxes[$i]}" "$end"; then
      echo "$label: at $(((i + 1) * STEP_MS)) ms it shows at ${boxes[$i]}, neither $start nor $end"
      exit 1
    fi
  done
  echo "$label: $start -> $end without travel"
}

message() { "$ANDROMEDA" msg "$1" > /dev/null; }
open_blue() {
  FILL_COLOR=0xFF0000FF "$ANDROMEDA_UNMAP_CLIENT" blue 500 400 > /dev/null 2>&1 &
  await_count 1
}
blue_id() { window_by_title blue | jq -r .id; }
close_blue() {
  message "window-close:$(blue_id)"
  await_count 0
}

"$ANDROMEDA_POINTER_CLIENT" 1280 720 move 5 5
scene "open a window" "$BLUE" open_blue
scene "snap a window" "$BLUE" message window-snap:left
scene "leave the workspace" "$BLUE" message workspace-switch:2
scene "come back to the workspace" "$BLUE" message workspace-switch:1
message window-move-to-scratchpad
scene "show the scratchpad" "$BLUE" message scratchpad-toggle
scene "hide the scratchpad" "$BLUE" message scratchpad-toggle
message scratchpad-toggle
scene "close a window" "$BLUE" close_blue
message scratchpad-toggle
"$ANDROMEDA" settle > /dev/null

mkfifo "$FIFO"
"$ANDROMEDA_POPUP_CLIENT" --popup-on-stdin < "$FIFO" > "$CLIENT_LOG" 2>&1 &
exec {popup_fd}> "$FIFO"
await_lines "$CLIENT_LOG" ready 1
open_menu() {
  "$ANDROMEDA_POINTER_CLIENT" 1280 720 move 640 360 click 272 > /dev/null
  await_lines "$CLIENT_LOG" popup-mapped 1
}
close_menu() {
  echo popup >&"$popup_fd"
  await_lines "$CLIENT_LOG" popup-closed 1
}
scene "open a popup" "$POPUP" open_menu
scene "close a popup" "$POPUP" close_menu
