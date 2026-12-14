#!/usr/bin/env bash
# The same client, same geometry and same app id: only the frame role changes.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

cat >> "$ANDROMEDA_CONFIG" <<'CONFIG'
[animation]
enabled = false
[colors]
backdrop = "#00FF00FF"
[appearance]
border_width = 0
outer_border_width = 0
CONFIG
"$ANDROMEDA" msg config-reload >/dev/null

probe() {
  local mode=$1 expected=$2 log="$ANDROMEDA_RUNTIME_DIR/frame-$1.log" shot="$ANDROMEDA_RUNTIME_DIR/frame-$1.png"
  DSK_FRAME="$mode" CHILD_BELOW=1 "$ANDROMEDA_SUBSURFACE_CLIENT" frame-probe >"$log" 2>&1 &
  local pid=$!
  await_lines "$log" 'mapped 1
  await_count 1
  "$ANDROMEDA" settle
  if [[ "$(grep '^frame-radius ' "$log")" != "frame-radius $expected" ]]; then
    cat "$log"; mismatch=1
  fi
  local x y
  read -r x y < <(window_by_title frame-probe | jq -r '"\(.x) \(.y)"')
  grim "$shot"
  # A blue scene lies below a transparent main surface. Its clipped corner exposes the green backdrop.
  local blue
  blue=$(magick "$shot" -crop "32x32+$x+$y" -channel B -separate -format '%[fx:round(1024*mean)]' info:)
  echo "frame role $mode: r$expected, $blue/1024 blue pixels"
  (( blue > 600 && blue < 1024 ))
  area[$mode]=$blue
  kill "$pid"
  wait "$pid" || true
  await_window_closed frame-probe
}

declare -a area
mismatch=0
probe 0 12
probe 1 24
(( mismatch == 0 && area[1] + 10 < area[0] ))
 1
  await_count 1
  "$ANDROMEDA" settle
  if [[ "$(grep '^frame-radius ' "$log")" != "frame-radius $expected" ]]; then
    cat "$log"; return 1
  fi
  local x y
  read -r x y < <(window_by_title frame-probe | jq -r '"\(.x) \(.y)"')
  grim "$shot"
  # A blue scene lies below a transparent main surface. Its clipped corner exposes the green backdrop.
  local blue
  blue=$(magick "$shot" -crop "32x32+$x+$y" -channel B -separate -format '%[fx:round(1024*mean)]' info:)
  echo "frame role $mode: r$expected, $blue/1024 blue pixels"
  (( blue > 600 && blue < 1024 ))
  area[$mode]=$blue
  kill "$pid"
  wait "$pid" || true
  await_window_closed frame-probe
}

declare -a area
probe 0 12
probe 1 24
(( area[1] + 10 < area[0] ))
