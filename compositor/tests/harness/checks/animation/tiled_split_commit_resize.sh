#!/usr/bin/env bash
# A client that commits its window geometry and its content in separate commits (Firefox, with its page in a subsurface)
# never leaves a hole in its tile while it resizes, whichever of the two lands first. Its last frame covers it while it
# shrinks; when it grows, nothing moves and the closed neighbour stays until both halves have landed. A page that lands
# before the geometry still shows the old picture, so the tile keeps its last frame until the page is drawn again.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly IMAGE="$ANDROMEDA_RUNTIME_DIR/split-commit.png"

cat >> "$ANDROMEDA_CONFIG" <<'CONFIG'

[colors]
backdrop = "#FF0000FF"

[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0
window_edge = false

[appearance.shadow]
enabled = false

[layout]
mode = "dwindle"
gap = 0
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null
"$ANDROMEDA" clock-freeze > /dev/null

fail=0
# Steps the clock through a motion; nothing but the two windows may show on the row across the middle.
expect_no_hole() {
  local label=$1 frames=$2 step holes
  for step in $(seq "$frames"); do
    "$ANDROMEDA" clock-advance 16 > /dev/null
    grim -g "0,356 1280x8" "$IMAGE"
    holes=$("$ANDROMEDA_PIXEL_PROBE" "$IMAGE" count 'r > 0.2')
    if ((holes > 0)); then
      echo "$label, frame $step: $((holes / 8)) px of backdrop show"
      fail=1
      return 0
    fi
  done
}

# A window can start opening after a clock step, so step until nothing runs.
opened() {
  "$ANDROMEDA" clock-advance 3000 > /dev/null
  "$ANDROMEDA" settle > /dev/null 2>&1
}

# The width the green tile covers from the left edge.
tile_width() {
  grim -g "0,356 1280x8" "$IMAGE"
  "$ANDROMEDA_PIXEL_PROBE" "$IMAGE" bbox 'g > 0.8' | cut -d' ' -f3
}

run_case() {
  local order=$1 title="split-$1" fifo="$ANDROMEDA_RUNTIME_DIR/split-$1" control_fd
  local log="$ANDROMEDA_RUNTIME_DIR/split-$1.log"
  mkfifo "$fifo"
  exec {control_fd}<> "$fifo"
  # A transparent parent, as Firefox's: only the green child covers the backdrop.
  CHILD_BELOW=1 CHILD_COLOR=0xFF00FF00 CHILD_ON_STDIN=1 RESIZE_ORDER=$order \
    "$ANDROMEDA_SUBSURFACE_CLIENT" "$title" 1280 720 < "$fifo" > "$log" 2>&1 &
  await_window "$title"
  await_until 20 0.025 opened

  FILL_COLOR=0xFF0000FF RESIZE_FILL_COLOR=0xFF0000FF \
    "$ANDROMEDA_UNMAP_CLIENT" "$title-side" 640 720 > "$ANDROMEDA_RUNTIME_DIR/$title-side.log" 2>&1 &
  await_window "$title-side"
  await_lines "$log" 'half-resized 640x720' 1 0.025
  expect_no_hole "shrinking, $order first" 12
  echo r >&"$control_fd"
  await_lines "$log" 'resized' 1 0.025
  expect_no_hole "shrunk, $order first" 12
  if [[ $order == stale ]]; then
    echo r >&"$control_fd"
    await_lines "$log" 'redrawn' 1 0.025
  fi
  "$ANDROMEDA" clock-advance 3000 > /dev/null

  "$ANDROMEDA" msg "window-close:$(window_by_title "$title-side" | jq -r .id)" > /dev/null
  await_lines "$log" 'half-resized 1280x720' 1 0.025
  expect_no_hole "growing, $order first" 8
  echo r >&"$control_fd"
  await_lines "$log" 'resized' 2 0.025
  if [[ $order == stale ]]; then
    expect_no_hole "grown over the old page" 1
    echo r >&"$control_fd"
    await_lines "$log" 'redrawn' 2 0.025
  fi
  "$ANDROMEDA" clock-advance 64 > /dev/null
  local moving final
  moving=$(tile_width)
  "$ANDROMEDA" clock-advance 3000 > /dev/null
  final=$(tile_width)
  # A page that lands first and is never drawn again is waited for until the time limit.
  if ((final != 1280)) || [[ $order != child ]] && ((moving <= 640 || moving >= 1280)); then
    echo "grown, $order first: the tile covers $moving px in the slide and $final px at rest"
    fail=1
  fi
}

run_case parent
"$ANDROMEDA" msg workspace-switch:2 > /dev/null
"$ANDROMEDA" clock-advance 3000 > /dev/null
run_case child
"$ANDROMEDA" msg workspace-switch:3 > /dev/null
"$ANDROMEDA" clock-advance 3000 > /dev/null
run_case stale
((fail == 0)) || exit 1
echo "a tile stays covered while its geometry and content resize in separate commits"
