#!/usr/bin/env bash
# Finger scrolling moves a Chromium as far as Andromeda's own apps: it makes 12 pixels of what they make 2.5, so it gets
# 2.5/12 of the distance. Its wheel, other apps, a Chromium whose own fix is on, and an app with a window rule keep
# what they had, and a slow scroll loses nothing to rounding.
set -euo pipefail

source "$ANDROMEDA_HARNESS_LIB"

readonly POINTER="${ANDROMEDA_POINTER_CLIENT:-./build-debug/tests/pointer-client}"
readonly SEAT_LOG="${ANDROMEDA_SEAT_LOG_CLIENT:-./build-debug/tests/seat-log-client}"
readonly STAND_IN="${ANDROMEDA_CHROMIUM_LOG_CLIENT:-./build-debug/tests/chromium-log-client}"
readonly BROWSER="$ANDROMEDA_RUNTIME_DIR/browser"

mkdir "$BROWSER"
cp "$STAND_IN" "$BROWSER/chrome"
: > "$BROWSER/chrome_100_percent.pak"

# window TITLE COMMAND...: the only window, ready for input
window() {
  local title=$1
  shift
  LOG_POINTER_INPUT=1 "$@" > "$ANDROMEDA_RUNTIME_DIR/$title.log" 2>&1 &
  client=$!
  await_active "$title"
  "$ANDROMEDA" settle > /dev/null
}
# known TITLE FACTOR: with a touchpad there, the program file is read when its window opens; a virtual one is not known
# before its first scroll, which has reached the window when this returns.
known() {
  "$POINTER" 1280 720 move 640 360 axis vertical 1 axis-stop vertical
  await_log_count "$ANDROMEDA_LOG" "touchpad scrolling of process $client (Chromium 156) is multiplied by $2 on Wayland"
  await_log_count "$ANDROMEDA_RUNTIME_DIR/$1.log" "pointer-axis-stop axis=0"
}
# The sum of the vertical axis values the window got, in thousandths.
moved() {
  awk '/^pointer-axis axis=0 / { split($3, v, "="); sum += v[2] } END { printf "%.0f", sum * 1000 }' \
    "$ANDROMEDA_RUNTIME_DIR/$1.log"
}
# scrolled TITLE WANTED SLACK WHAT POINTER-COMMAND...: thousandths of a unit
scrolled() {
  local title=$1 wanted=$2 slack=$3 what=$4 before got
  shift 4
  before=$(moved "$title")
  "$POINTER" 1280 720 move 640 360 "$@" axis-stop vertical pause 50
  for _ in $(seq 40); do
    got=$(($(moved "$title") - before))
    ((got >= wanted - slack && got <= wanted + slack)) && return 0
    sleep 0.05
  done
  echo "$what: got $got thousandths of a unit, want $wanted"
  exit 1
}
gone() {
  kill "$client"
  wait "$client" 2> /dev/null || true
  await_count 0
}

window browser "$BROWSER/chrome" browser
known browser 0.208
scrolled browser 25000 5 "a finger scroll in a Chromium" axis vertical 60 axis vertical 60
slow=()
for _ in $(seq 60); do slow+=(axis vertical 0.25); done
# The log rounds each of the 60 values, and rounding without the rest would be 65 short.
scrolled browser 3125 30 "a slow finger scroll in a Chromium" "${slow[@]}"
scrolled browser 15000 5 "a wheel notch in a Chromium" notch 1
gone

window other "$SEAT_LOG" other
scrolled other 120000 5 "a finger scroll in another app" axis vertical 60 axis vertical 60
gone

window fixed "$BROWSER/chrome" fixed --enable-features=WaylandUnscaledTouchpadScrolling
known fixed 1.000
scrolled fixed 120000 5 "a finger scroll in a Chromium with its own fix on" axis vertical 60 axis vertical 60
gone

cat >> "$ANDROMEDA_CONFIG" <<'EOF'

[[window_rule]]
match.title = "^ruled$"
touchpad_scroll_factor = 1.0
EOF
"$ANDROMEDA" msg config-reload > /dev/null
window ruled "$BROWSER/chrome" ruled
scrolled ruled 120000 5 "a finger scroll in a Chromium with a window rule" axis vertical 60 axis vertical 60
echo "finger scrolling moves a Chromium as far as Andromeda's own apps, and nothing else changes"
