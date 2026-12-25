#!/usr/bin/env bash
# harness: outputs=2
# dsk_surface_v1.set_capture_excluded: only the session shell may ask. Screenshots and screen casts then show what lies
# under its layer surface and the surface's popup, also in a capture of an output that mirrors it (magnified too), a
# window capture of its excluded window is black, and clearing it shows the surface again.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly LAYER_CLIENT="${ANDROMEDA_LAYER_CLIENT:-./build-debug/tests/layer-client}"
# The harness trusts binaries in its runtime directory, and a trusted andromeda-shell is the session shell.
readonly SHELL_LAYER="$ANDROMEDA_RUNTIME_DIR/shell-layer/andromeda-shell"
readonly SHELL_WINDOW="$ANDROMEDA_RUNTIME_DIR/shell-window/andromeda-shell"
readonly LOG="$ANDROMEDA_RUNTIME_DIR/dsk-excluded.log"
readonly FIFO="$ANDROMEDA_RUNTIME_DIR/dsk-excluded.fifo"
readonly SHOT="$ANDROMEDA_RUNTIME_DIR/dsk-excluded.png"
readonly CAST_LOG="$ANDROMEDA_RUNTIME_DIR/dsk-excluded-cast.log"
readonly CAPTURE_LOG="$ANDROMEDA_RUNTIME_DIR/dsk-excluded-capture.log"
readonly CAPTURE_FIFO="$ANDROMEDA_RUNTIME_DIR/dsk-excluded-capture.fifo"
readonly WINDOW_LOG="$ANDROMEDA_RUNTIME_DIR/dsk-excluded-window.log"
readonly WINDOW_SHOT="$ANDROMEDA_RUNTIME_DIR/dsk-excluded-window.png"
readonly REGION="400x20+100+10"
readonly OUTPUT_REGION="1280x720+0+0"
readonly BLUE='b > 0.5 && r < 0.3'
readonly WHITE='r > 0.95 && g > 0.95 && b > 0.95'
readonly BLACK='r < 0.05 && g < 0.05 && b < 0.05'

if [[ ! -x $LAYER_CLIENT ]]; then
  echo "required harness clients are not built"
  exit 1
fi

cat >> "$ANDROMEDA_CONFIG" <<'CONF'

[animation]
enabled = false

[colors]
backdrop = "#FFFFFFFF"
CONF
CONFIG=$(< "$ANDROMEDA_CONFIG")
"$ANDROMEDA" msg config-reload > /dev/null

mkdir -p "${SHELL_LAYER%/*}" "${SHELL_WINDOW%/*}"
cp "$LAYER_CLIENT" "$SHELL_LAYER"
cp "$ANDROMEDA_SUBSURFACE_CLIENT" "$SHELL_WINDOW"

pids=()
trap 'kill "${pids[@]}" 2> /dev/null || true' EXIT

mkfifo "$FIFO"
exec {control_fd}<> "$FIFO"

# start_bar <binary>: a 40 px bar on HEADLESS-1 that takes control commands.
start_bar() {
  LAYER_DSK_VERSION=36 LAYER_CONTROL=1 "$1" HEADLESS-1 40 <&"$control_fd" > "$LOG" 2>&1 &
  bar_pid=$!
  pids+=("$bar_pid")
  await_lines "$LOG" ready 1
}

# Sends one control command and waits for its "done LABEL".
layer() {
  local label
  read -r _ label _ <<< "$1"
  printf '%s\n' "$1" >&"$control_fd"
  await_lines "$LOG" "done $label " 1
}

# Prints "<blue pixels> <white pixels>" in a region (default: the bar strip) of a fresh screenshot of HEADLESS-1.
probe() {
  "$ANDROMEDA" settle
  grim -o HEADLESS-1 "$SHOT"
  "$ANDROMEDA_PIXEL_PROBE" "$SHOT" count "$BLUE" "$WHITE" "${1:-$REGION}"
}

# Any other client's request does nothing.
start_bar "$LAYER_CLIENT"
layer "color plain FF2040A0"
layer "dsk-exclude ignored 1"
read -r other_blue other_white < <(probe)
if ((other_blue < 7000)); then
  echo "a client that is not the shell left its bar out of a screenshot: $other_blue blue, $other_white white of 8000"
  exit 1
fi
kill "$bar_pid"
wait "$bar_pid" || true

start_bar "$SHELL_LAYER"
layer "color plain FF2040A0"
layer "dsk-exclude hide 1"
read -r hidden_blue hidden_white < <(probe)
if ((hidden_blue != 0 || hidden_white < 7000)); then
  echo "an excluded bar shows in a screenshot: $hidden_blue blue, $hidden_white white of 8000 pixels"
  exit 1
fi
layer "dsk-exclude show 0"
read -r shown_blue shown_white < <(probe)
if ((shown_blue < 7000)); then
  echo "the bar stays out of screenshots after set_capture_excluded 0: $shown_blue of 8000 pixels blue"
  exit 1
fi

# captured <log> <output> <colour>: waits for one more captured frame whose top-left pixel, the bar's, has the colour.
captured() {
  local pattern="pixels $2 uniform=. color=..$3" seen
  seen=$(grep -c "^$pattern" "$1" || true)
  "${@:4}" > /dev/null
  if ! await_lines "$1" "$pattern" $((seen + 1)) > /dev/null; then
    echo "after '${*:4}' no capture of $2 showed $3: $(grep '^pixels' "$1" | tail -3 | tr '\n' '|')"
    exit 1
  fi
}

# A screen cast that runs while the bar changes.
CAPTURE_PIXELS=1 "$ANDROMEDA_CAPTURE_CLIENT" --output HEADLESS-1 > "$CAST_LOG" 2>&1 &
pids+=($!)
await_lines "$CAST_LOG" 'pixels HEADLESS-1 uniform=. color=..2040a0' 1 > /dev/null
captured "$CAST_LOG" HEADLESS-1 ffffff layer "dsk-exclude cast 1"
captured "$CAST_LOG" HEADLESS-1 2040a0 layer "dsk-exclude cast-back 0"
kill "${pids[-1]}"
wait "${pids[-1]}" || true

# Mirroring: a capture session on HEADLESS-2 outlives its wl_output when HEADLESS-2 starts to mirror HEADLESS-1, and
# then reads the mirror's frames.
"$ANDROMEDA_POINTER_CLIENT" 100 100 move 25 50 > /dev/null
mkfifo "$CAPTURE_FIFO"
CAPTURE_PIXELS=1 CAPTURE_CONTROL=1 "$ANDROMEDA_CAPTURE_CLIENT" --output HEADLESS-2 --save "$SHOT.mirror" \
  < "$CAPTURE_FIFO" > "$CAPTURE_LOG" 2>&1 &
pids+=($!)
exec {capture_fd}> "$CAPTURE_FIFO"
await_lines "$CAPTURE_LOG" 'session-ready HEADLESS-2' 1
printf '%s\n\n[output.HEADLESS-2]\nmirror = "HEADLESS-1"\n' "$CONFIG" > "$ANDROMEDA_CONFIG"
"$ANDROMEDA" msg config-reload > /dev/null
captured "$CAPTURE_LOG" HEADLESS-2 2040a0 layer "color mirror-shown FF2040A0"
captured "$CAPTURE_LOG" HEADLESS-2 ffffff layer "dsk-exclude mirrored 1"

# Magnifier: three zoom-in steps at the top-left corner draw the bar twice as tall, over the strip below it.
"$ANDROMEDA_POINTER_CLIENT" 1 1 move 0 0 > /dev/null
for _ in 1 2 3; do "$ANDROMEDA" msg zoom-in > /dev/null; done
"$ANDROMEDA" settle > /dev/null
echo "sync magnified" >&"$capture_fd"
await_lines "$CAPTURE_LOG" 'synced magnified ' 1
cp "$SHOT.mirror" "$SHOT"
read -r zoomed_blue zoomed_white < <("$ANDROMEDA_PIXEL_PROBE" "$SHOT" count "$BLUE" "$WHITE" "400x20+100+50")
"$ANDROMEDA" msg zoom-reset > /dev/null
"$ANDROMEDA" settle > /dev/null
if ((zoomed_blue != 0 || zoomed_white < 7000)); then
  echo "a magnified excluded bar shows on a mirror: $zoomed_blue blue, $zoomed_white white of 8000 pixels"
  exit 1
fi
exec {capture_fd}>&-
printf '%s\n' "$CONFIG" > "$ANDROMEDA_CONFIG"
"$ANDROMEDA" msg config-reload > /dev/null

# A popup of an excluded surface goes with it.
layer "popup menu 100"
await_lines "$LOG" popup-mapped 1
read -r popup_blue popup_white < <(probe "60x30+110+45")
if ((popup_blue != 0 || popup_white < 1700)); then
  echo "the popup of an excluded bar shows in a screenshot: $popup_blue blue, $popup_white white of 1800 pixels"
  exit 1
fi
layer "dsk-exclude popup-back 0"
read -r popup_shown popup_rest < <(probe "60x30+110+45")
if ((popup_shown < 1700)); then
  echo "the popup does not come back with its bar: $popup_shown blue, $popup_rest white of 1800 pixels"
  exit 1
fi
layer "dsk-exclude popup-gone 1"

# An excluded window: its red surface and blue subsurface leave the screenshot, and its own capture is black.
EXCLUDE=1 "$SHELL_WINDOW" excluded-window > "$WINDOW_LOG" 2>&1 &
pids+=($!)
await_lines "$WINDOW_LOG" mapped 1
"$ANDROMEDA" settle
window_id=$("$ANDROMEDA" windows --json | jq -r '.[] | select(.app_id == "excluded-window") | .id')
grim -o HEADLESS-1 "$SHOT"
read -r screen_blue screen_red < <(
  "$ANDROMEDA_PIXEL_PROBE" "$SHOT" count "$BLUE" 'r > 0.5 && g < 0.3 && b < 0.3' "$OUTPUT_REGION"
)
if ((screen_blue != 0 || screen_red != 0)); then
  echo "an excluded window shows in a screenshot: $screen_blue blue, $screen_red red pixels"
  exit 1
fi
if ! timeout 10 grim -T "$window_id" "$WINDOW_SHOT" 2> "$WINDOW_LOG.grim"; then
  echo "grim cannot capture an excluded window: $(tail -1 "$WINDOW_LOG.grim")"
  exit 1
fi
read -r window_blue window_black < <("$ANDROMEDA_PIXEL_PROBE" "$WINDOW_SHOT" count "$BLUE" "$BLACK")
if ((window_blue != 0 || window_black < 10000)); then
  echo "a window capture shows an excluded window: $window_blue blue, $window_black black pixels"
  exit 1
fi

# still_pixels: prints "<blue> <red> <white>" of the picture a fresh still of HEADLESS-1 hands out.
still_pixels() {
  local dir="$ANDROMEDA_RUNTIME_DIR/dsk-excluded-still" client
  rm -rf "$dir"
  mkdir -p "$dir"
  mkfifo "$dir/control"
  exec {still_fd}<> "$dir/control"
  STILL_DIR="$dir" "$ANDROMEDA_STILL_CLIENT" <&"$still_fd" > "$dir/log" 2>&1 &
  client=$!
  pids+=("$client")
  await_lines "$dir/log" ready 1 > /dev/null
  printf 'still\n' >&"$still_fd"
  await_lines "$dir/log" 'still 1 done' 1 > /dev/null
  "$ANDROMEDA_PIXEL_PROBE" "$dir/frame-HEADLESS-1.png" count "$BLUE" 'r > 0.5 && g < 0.3 && b < 0.3' "$WHITE" \
    "$OUTPUT_REGION"
  # The compositor holds one still at a time: this one has to be gone before the next.
  printf 'destroy\n' >&"$still_fd"
  await_lines "$dir/log" released 1 > /dev/null
  kill "$client"
  wait "$client" 2> /dev/null || true
  exec {still_fd}>&-
}

# A still leaves the excluded bar and window out as well, and has the bar once it is no longer excluded.
read -r still_blue still_red still_white < <(still_pixels)
if ((still_blue != 0 || still_red != 0 || still_white < 100000)); then
  echo "a still shows excluded surfaces: $still_blue blue, $still_red red, $still_white white pixels"
  exit 1
fi
layer "dsk-exclude still-back 0"
read -r still_shown _ < <(still_pixels)
if ((still_shown < 20000)); then
  echo "a still misses the bar after set_capture_excluded 0: $still_shown blue pixels"
  exit 1
fi
echo "other $other_blue blue; excluded $hidden_blue/$hidden_white; cleared $shown_blue; zoomed" \
  "$zoomed_blue/$zoomed_white; popup $popup_blue/$popup_white; screen $screen_blue/$screen_red;" \
  "window capture $window_blue/$window_black"
