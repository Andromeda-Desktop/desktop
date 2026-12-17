#!/usr/bin/env bash
# A window thumbnail source (andromeda_toplevel_thumbnail_manager_v1) offers a buffer no larger than the asked size that
# keeps the window's aspect within 1 px and shows what the full-size capture shrunk to that size shows: at output scale
# 1 and 2, for two clients with two sizes at once, across a resize and a scale change of a running session, with a
# bound larger than the window (native size, no upscale), and for a secure window (black, as its full capture). A zero
# bound is a protocol error.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly BASE_CONFIG="$ANDROMEDA_RUNTIME_DIR/thumbnail-base.toml"
readonly CLIENT_LOG="$ANDROMEDA_RUNTIME_DIR/thumbnail-client.log"
readonly SECURE_LOG="$ANDROMEDA_RUNTIME_DIR/thumbnail-secure.log"
readonly FULL_IMAGE="$ANDROMEDA_RUNTIME_DIR/thumbnail-full.png"
readonly BLUE='b > 0.9 && r < 0.1 && g < 0.1'
readonly RED='r > 0.9 && g < 0.1 && b < 0.1'
readonly BLACK='r < 0.02 && g < 0.02 && b < 0.02'
# Mean channel difference (0..255) from the full-size capture shrunk the old way; only the blue and red edge differs.
readonly MAX_MEAN_DIFFERENCE=3
cp "$ANDROMEDA_CONFIG" "$BASE_CONFIG"

configure() {
  cat "$BASE_CONFIG" > "$ANDROMEDA_CONFIG"
  cat >> "$ANDROMEDA_CONFIG" <<CONFIG
[animation]
enabled = false
[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0
[appearance.shadow]
enabled = false
[appearance.blur]
enabled = false
[output.HEADLESS-1]
mode = "3200x2000"
scale = $1
position = [0, 0]
[[window_rule]]
match.app_id = "^thumbnail-"
default_floating = true
default_floating_size_px = { width = 1000, height = 800 }
default_position = { x = 100, y = 100, anchor = "top_left" }
CONFIG
  "$ANDROMEDA" msg config-reload > /dev/null
  "$ANDROMEDA" settle > /dev/null
}

pids=()
trap 'kill "${pids[@]}" 2> /dev/null || true' EXIT

configure 1
# A blue child covers the window; its red parent is inset by 300 px, so the window shows a blue band along the top and
# left edges around a red block: a crop, offset or scale error moves the edge.
OFFSET_GEOMETRY=300 "$ANDROMEDA_SUBSURFACE_CLIENT" thumbnail-source 1000 800 > "$CLIENT_LOG" 2>&1 &
pids+=($!)
await_lines "$CLIENT_LOG" mapped 1
"$ANDROMEDA" settle > /dev/null
window_id=$("$ANDROMEDA" windows --json | jq -r '.[] | select(.app_id == "thumbnail-source") | .id')
[[ -n $window_id ]] || { echo 'the thumbnail-source window did not map'; exit 1; }

# Prints "WIDTH HEIGHT" of the window's full-size capture, written to FULL_IMAGE.
full_capture() {
  "$ANDROMEDA" settle > /dev/null
  grim -T "$1" "$FULL_IMAGE"
  tr 'x' ' ' <<< "$("$ANDROMEDA_PIXEL_PROBE" "$FULL_IMAGE" size)"
}

# The last "constraints" size of a capture log as "WIDTH HEIGHT".
last_constraints() {
  awk '$1 == "constraints" { size = $3 " " $4 } END { print size }' "$1"
}

# Fails unless WIDTHxHEIGHT is within MAX_WxMAX_H, no larger than the native NATIVE_WxNATIVE_H, fills one bound (or is
# native), and keeps the native aspect within 1 px.
expect_fits() {
  local width=$1 height=$2 max_width=$3 max_height=$4 native_width=$5 native_height=$6 description=$7
  if ! awk -v w="$width" -v h="$height" -v mw="$max_width" -v mh="$max_height" -v nw="$native_width" \
    -v nh="$native_height" 'BEGIN {
      if (w < 1 || h < 1 || w > mw || h > mh || w > nw || h > nh) exit 1
      if (w != mw && h != mh && !(w == nw && h == nh)) exit 1
      dh = h - w * nh / nw; dw = w - h * nw / nh
      if (dh < -1 || dh > 1 || dw < -1 || dw > 1) exit 1
    }'; then
    echo "$description: a ${max_width}x${max_height} thumbnail of a ${native_width}x${native_height} window offered ${width}x${height}"
    exit 1
  fi
}

# Takes one thumbnail of the window into IMAGE; sets width and height to the size its session offered.
thumbnail() {
  local id=$1 bounds=$2 image=$3 log
  log="${image%.png}.log"
  "$ANDROMEDA_CAPTURE_CLIENT" --window "$id" --thumbnail "$bounds" --save "$image" > "$log" 2>&1 &
  local pid=$!
  if ! await_lines "$log" 'saved ' 1 > /dev/null; then
    echo "a ${bounds} thumbnail of $id delivered no frame: $(tr '\n' '|' < "$log")"
    exit 1
  fi
  kill "$pid" 2> /dev/null || true
  wait "$pid" 2> /dev/null || true
  read -r width height < <(last_constraints "$log")
}

# The thumbnail fits its bounds and matches the full capture shrunk to its size.
expect_thumbnail() {
  local bounds=$1 description=$2 image native_width native_height width height mean largest blue red
  image="$ANDROMEDA_RUNTIME_DIR/thumbnail-${bounds}.png"
  read -r native_width native_height < <(full_capture "$window_id")
  thumbnail "$window_id" "$bounds" "$image"
  expect_fits "$width" "$height" "${bounds%x*}" "${bounds#*x}" "$native_width" "$native_height" "$description"
  [[ $("$ANDROMEDA_PIXEL_PROBE" "$image" size) == "${width}x${height}" ]] || {
    echo "$description: the saved frame is $("$ANDROMEDA_PIXEL_PROBE" "$image" size), the session offered ${width}x${height}"
    exit 1
  }
  read -r blue red < <("$ANDROMEDA_PIXEL_PROBE" "$image" count "$BLUE" "$RED")
  if ((blue == 0 || red == 0)); then
    echo "$description: the thumbnail lacks the window's blue band or red block ($blue blue, $red red pixels)"
    exit 1
  fi
  read -r mean largest < <("$ANDROMEDA_PIXEL_PROBE" "$FULL_IMAGE" shrink-diff "$image")
  if ! awk -v mean="$mean" -v limit="$MAX_MEAN_DIFFERENCE" 'BEGIN { exit !(mean <= limit) }'; then
    echo "$description: the thumbnail differs from the shrunk full capture by $mean on average (largest $largest)"
    exit 1
  fi
  differences+="${differences:+, }$description $mean/$largest"
}
differences=''

expect_thumbnail 192x124 'scale 1'
expect_thumbnail 4000x4000 'a bound larger than the window at scale 1'
read -r native_width native_height < <(full_capture "$window_id")
read -r width height < <(last_constraints "$ANDROMEDA_RUNTIME_DIR/thumbnail-4000x4000.log")
[[ "$width $height" == "$native_width $native_height" ]] || {
  echo "a bound larger than the window offered ${width}x${height}, not its native ${native_width}x${native_height}"
  exit 1
}

# Two clients with two sizes hold independent sessions on one window, through resizes and a scale change. The 192x124
# client destroys its source object once the session exists; the session keeps working.
readonly LIVE_LOG="$ANDROMEDA_RUNTIME_DIR/thumbnail-live.log"
readonly WIDE_LOG="$ANDROMEDA_RUNTIME_DIR/thumbnail-wide.log"
"$ANDROMEDA_CAPTURE_CLIENT" --window "$window_id" --thumbnail 192x124 --drop-source > "$LIVE_LOG" 2>&1 &
pids+=($!)
"$ANDROMEDA_CAPTURE_CLIENT" --window "$window_id" --thumbnail 1500x1500 > "$WIDE_LOG" 2>&1 &
pids+=($!)
await_lines "$LIVE_LOG" 'frame ' 1
await_lines "$WIDE_LOG" 'frame ' 1

# The session's current constraints fit BOUNDS for the window's last full capture.
expect_current() {
  local log=$1 bounds=$2 description=$3 width height
  read -r width height < <(last_constraints "$log")
  expect_fits "$width" "$height" "${bounds%x*}" "${bounds#*x}" "$native_width" "$native_height" "$description"
}

# After a change from line FROM of LOG, the session delivers a frame of its current constraints, which fit BOUNDS and
# keep the aspect of the window's last full capture.
expect_live() {
  local log=$1 bounds=$2 from=$3 description=$4 width='' height=''
  for _ in $(seq 100); do
    read -r width height < <(last_constraints "$log") || true
    if [[ -n $width ]] && awk -v w="$width" -v h="$height" -v nw="$native_width" -v nh="$native_height" \
      'BEGIN { d = h - w * nh / nw; exit !(d >= -1 && d <= 1) }' \
      && tail -n +"$from" "$log" | grep -q "^frame .* $width $height\$"; then
      break
    fi
    sleep 0.05
  done
  expect_fits "${width:-0}" "${height:-0}" "${bounds%x*}" "${bounds#*x}" "$native_width" "$native_height" "$description"
  tail -n +"$from" "$log" | grep -q "^frame .* $width $height\$" || {
    echo "$description: no frame at ${width}x${height}: $(tail -n +"$from" "$log" | tr '\n' '|')"
    exit 1
  }
}

read -r native_width native_height < <(full_capture "$window_id")
expect_current "$LIVE_LOG" 192x124 'the 192x124 session at scale 1'
expect_current "$WIDE_LOG" 1500x1500 'the 1500x1500 session at scale 1'

window_size_is() {
  [[ $("$ANDROMEDA" windows --json | jq -r --arg id "$window_id" '.[] | select(.id == $id) | "\(.w) \(.h)"') == "$1 $2" ]]
}
resize() {
  "$ANDROMEDA" msg window-toggle-fullscreen > /dev/null
  await_until "$AWAIT_TRIES" "$AWAIT_STEP" window_size_is "$1" "$2" || {
    echo "the window did not reach ${1}x${2}: $("$ANDROMEDA" windows --json | jq -c '.[] | [.app_id, .w, .h]')"
    exit 1
  }
  read -r native_width native_height < <(full_capture "$window_id")
}
line_after() { echo $(($(wc -l < "$1") + 1)); }

"$ANDROMEDA" msg "window-focus:$window_id" > /dev/null
live_from=$(line_after "$LIVE_LOG")
wide_from=$(line_after "$WIDE_LOG")
resize 3200 2000
expect_live "$LIVE_LOG" 192x124 "$live_from" 'the 192x124 session after a resize to fullscreen'
expect_live "$WIDE_LOG" 1500x1500 "$wide_from" 'the 1500x1500 session after a resize to fullscreen'
live_from=$(line_after "$LIVE_LOG")
wide_from=$(line_after "$WIDE_LOG")
resize 1000 800
expect_live "$LIVE_LOG" 192x124 "$live_from" 'the 192x124 session after a resize back'
expect_live "$WIDE_LOG" 1500x1500 "$wide_from" 'the 1500x1500 session after a resize back'

# At scale 2 the 192x124 session keeps its size and picture (its render scale is set by the bound), while the
# 1500x1500 session, native at scale 1, now hits its bound.
wide_from=$(line_after "$WIDE_LOG")
configure 2
read -r native_width native_height < <(full_capture "$window_id")
expect_live "$WIDE_LOG" 1500x1500 "$wide_from" 'the 1500x1500 session after a scale change to 2'
expect_current "$LIVE_LOG" 192x124 'the 192x124 session after a scale change to 2'
expect_thumbnail 192x124 'scale 2'
expect_thumbnail 4000x4000 'a bound larger than the window at scale 2'
read -r native_width native_height < <(full_capture "$window_id")
read -r width height < <(last_constraints "$ANDROMEDA_RUNTIME_DIR/thumbnail-4000x4000.log")
[[ "$width $height" == "$native_width $native_height" ]] || {
  echo "a bound larger than the window at scale 2 offered ${width}x${height}, not its native ${native_width}x${native_height}"
  exit 1
}

# A zero bound is the invalid_size protocol error.
readonly ZERO_LOG="$ANDROMEDA_RUNTIME_DIR/thumbnail-zero.log"
"$ANDROMEDA_CAPTURE_CLIENT" --window "$window_id" --thumbnail 0x124 > "$ZERO_LOG" 2>&1 || true
grep -q '^protocol-error andromeda_toplevel_thumbnail_manager_v1 0$' "$ZERO_LOG" || {
  echo "a zero bound was not the invalid_size error: $(tr '\n' '|' < "$ZERO_LOG")"
  exit 1
}

# A secure window: its thumbnail is black, as its full capture is.
SECURE=child "$ANDROMEDA_SUBSURFACE_CLIENT" thumbnail-secure 1000 800 > "$SECURE_LOG" 2>&1 &
pids+=($!)
await_lines "$SECURE_LOG" mapped 1
"$ANDROMEDA" settle > /dev/null
secure_id=$("$ANDROMEDA" windows --json | jq -r '.[] | select(.app_id == "thumbnail-secure") | .id')
read -r native_width native_height < <(full_capture "$secure_id")
read -r full_blue full_black < <("$ANDROMEDA_PIXEL_PROBE" "$FULL_IMAGE" count "$BLUE" "$BLACK")
if ((full_blue != 0 || full_black != native_width * native_height)); then
  echo "the full capture of a secure window is not black: $full_blue blue, $full_black black pixels"
  exit 1
fi
readonly SECURE_IMAGE="$ANDROMEDA_RUNTIME_DIR/thumbnail-secure.png"
thumbnail "$secure_id" 192x124 "$SECURE_IMAGE"
expect_fits "$width" "$height" 192 124 "$native_width" "$native_height" 'a secure window'
read -r secure_blue secure_black < <("$ANDROMEDA_PIXEL_PROBE" "$SECURE_IMAGE" count "$BLUE" "$BLACK")
if ((secure_blue != 0 || secure_black != width * height)); then
  echo "the thumbnail of a secure window is not black: $secure_blue blue, $secure_black black pixels"
  exit 1
fi

echo "window thumbnail sources fit their bounds, keep the aspect, match the shrunk full capture (mean/largest difference: $differences) and follow resizes and scale changes"
