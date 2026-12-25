#!/usr/bin/env bash
# harness: outputs=2
# A window over the edge of two screens comes once in a still, as sharp as the sharper screen shows it, whichever screen
# draws its frame first.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"
fail() { echo "$1"; exit 1; }

readonly DIR="$ANDROMEDA_RUNTIME_DIR/still-scale"
mkdir -p "$DIR"
pids=()
trap 'kill "${pids[@]}" 2> /dev/null || true' EXIT

# Writes a config in which $1 has twice the pixels of the other screen, takes a still and checks the window's picture.
check() {
  local sharp=$1 log="$DIR/$1.log" lines line
  sed -i '/^# still-scale$/,$d' "$ANDROMEDA_CONFIG"
  cat >> "$ANDROMEDA_CONFIG" << CONFIG
# still-scale
[animation]
enabled = false
[appearance]
border_width = 0
outer_border_width = 0
[appearance.shadow]
enabled = false
[output.$sharp]
scale = 2.0
[[window_rule]]
match.title = "^still-edge$"
default_floating = true
default_output = "$sharp"
default_floating_size_px = { width = 480, height = 200 }
default_position = { x = 400, y = 80, anchor = "top_left" }
CONFIG
  "$ANDROMEDA" msg config-reload > /dev/null
  "$ANDROMEDA" settle > /dev/null

  APP_ID=still-edge "$ANDROMEDA_UNMAP_CLIENT" still-edge 480 200 > "$DIR/window.log" 2>&1 &
  local window=$!
  pids+=("$window")
  await_lines "$DIR/window.log" mapped 1
  "$ANDROMEDA" settle > /dev/null

  rm -f "$DIR/control"
  mkfifo "$DIR/control"
  exec {control}<> "$DIR/control"
  STILL_DIR="$DIR" "$ANDROMEDA_STILL_CLIENT" <&"$control" > "$log" 2>&1 &
  local client=$!
  pids+=("$client")
  await_lines "$log" 'ready' 1
  printf 'still\n' >&"$control"
  await_lines "$log" 'still 1 done' 1
  lines=$(grep -c '^still 1 window still-edge ' "$log" || true)
  [[ $lines == 1 ]] || fail "$sharp is sharper: the window came $lines times, want once: $(cat "$log")"
  line=$(grep '^still 1 window still-edge ' "$log")
  read -r width height < <(sed -E 's/.* box -?[0-9]+ -?[0-9]+ ([0-9]+) ([0-9]+) .*/\1 \2/' <<< "$line")
  [[ $line == *" buffer $((width * 2))x$((height * 2))"* ]] || fail "$sharp is sharper: the window's buffer is not twice its box: $line"
  exec {control}>&-
  kill "$client" "$window"
  wait "$client" "$window" 2> /dev/null || true
  "$ANDROMEDA" settle > /dev/null
}

check HEADLESS-1
check HEADLESS-2
echo "a window over two screens comes once, at the sharper screen's scale"
