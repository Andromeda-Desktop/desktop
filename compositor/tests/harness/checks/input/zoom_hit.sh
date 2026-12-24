#!/usr/bin/env bash
# input.accessibility.zoom: a finger lands on what the magnifier shows under it, in full screen and through the lens,
# and turning zoom off leaves neither a magnified frame nor a caret or focus listener.
# harness: outputs=2
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly OBSERVER="${ANDROMEDA_SEAT_LOG_CLIENT:-./build-debug/tests/seat-log-client}"
readonly DESKTOP=${ANDROMEDA_DESKTOP_CLIENT:-./build-debug/tests/desktop-client}
readonly SHELL_LOG="$ANDROMEDA_RUNTIME_DIR/zoom-shell.log"
readonly SHELL_FIFO="$ANDROMEDA_RUNTIME_DIR/zoom-shell-control"
readonly PLAIN="$ANDROMEDA_RUNTIME_DIR/zoom-off-before.png"
readonly SHOWN="$ANDROMEDA_RUNTIME_DIR/zoom-on.png"
readonly AFTER="$ANDROMEDA_RUNTIME_DIR/zoom-off-after.png"

cat >> "$ANDROMEDA_CONFIG" <<'CONF'

[animation]
enabled = false
CONF
mirror_open HEADLESS-2 HEADLESS-1

"$OBSERVER" zoom-left > /dev/null 2>&1 &
await_active zoom-left
"$OBSERVER" zoom-right > /dev/null 2>&1 &
await_active zoom-right
mkfifo "$SHELL_FIFO"
exec {shell_fd}<> "$SHELL_FIFO"
DESKTOP_CLIENT_SHELL_VERSION=14 "$DESKTOP" shell-events <&"$shell_fd" > "$SHELL_LOG" 2>&1 &
await_events "$SHELL_LOG" ready 1 "the shell stand-in"

field() { "$ANDROMEDA" windows --json | jq -r --arg t "$1" ".[] | select(.title == \$t) | .$2"; }
left=zoom-left
right=zoom-right
if (($(field zoom-left x) > $(field zoom-right x))); then
  left=zoom-right
  right=zoom-left
fi
boundary=$(field "$right" x)
listening() { grep '^zoom-follow' "$SHELL_LOG" | tail -n 1; }
# tap X Y: a finger at a point of the 1280x720 screen, which is where the eye has it.
tap() {
  local x y
  read -r x y < <(awk -v x="$1" -v y="$2" 'BEGIN { print x / 1280, y / 720 }')
  "$ANDROMEDA" touch-test down "$x" "$y" > /dev/null
  "$ANDROMEDA" touch-test up "$x" "$y" > /dev/null
}
# lands WINDOW OTHER X Y WHAT: with OTHER focused, a tap at X Y focuses WINDOW.
lands() {
  "$ANDROMEDA" msg "window-focus:$(field "$2" id)" > /dev/null
  await_active "$2"
  tap "$3" "$4"
  await_active "$1" || { echo "$5"; exit 1; }
}

"$ANDROMEDA_POINTER_CLIENT" 1280 720 move 1279 719 > /dev/null
mirror_shot "$PLAIN"

"$DESKTOP" settings-set input.accessibility.zoom_level 4
"$DESKTOP" settings-set input.accessibility.zoom true
trap 'rm -f "$(dirname "$ANDROMEDA_CONFIG")/settings.toml"' EXIT
await_lines "$SHELL_LOG" 'zoom-follow sources=3$' 1
"$ANDROMEDA_POINTER_CLIENT" 1280 720 move 160 90 > /dev/null
mirror_shot "$SHOWN"
if magick compare -metric AE "$PLAIN" "$SHOWN" null: > /dev/null 2>&1; then
  echo "zoom is on and the screen shows the unmagnified frame"
  exit 1
fi
# Full screen shows the top left quarter of the width: the right half of the screen holds the left window.
lands "$left" "$right" $((boundary + 200)) 360 "full screen: the tap went past what the magnifier shows"

"$DESKTOP" settings-set input.accessibility.zoom_style lens
"$ANDROMEDA_POINTER_CLIENT" 1280 720 move $((boundary + 80)) 360 > /dev/null
"$ANDROMEDA" settle > /dev/null
# The lens spans the boundary: left of it on the screen it shows the right window.
lands "$right" "$left" $((boundary - 40)) 360 "lens: the tap went past what the lens shows"
lands "$left" "$right" 40 360 "lens: a tap outside it moved"

"$ANDROMEDA" msg zoom-toggle > /dev/null
await_lines "$SHELL_LOG" 'zoom-follow sources=0$' 2
"$ANDROMEDA" msg "window-focus:$(field zoom-right id)" > /dev/null
"$ANDROMEDA_POINTER_CLIENT" 1280 720 move 1279 719 > /dev/null
mirror_shot "$AFTER"
if ! "$ANDROMEDA" zoom --json | jq -e '.[0].factor == 1' > /dev/null || [[ $(listening) != "zoom-follow sources=0" ]]; then
  echo "turned off: $("$ANDROMEDA" zoom --json), the shell heard '$(listening)'"
  exit 1
fi
lands "$right" "$left" $((boundary + 200)) 360 "turned off: a tap is still mapped"
differing=$(magick compare -metric AE "$PLAIN" "$AFTER" null: 2>&1 || true)
if (($(awk -v d="${differing%% *}" 'BEGIN { printf "%d", d }') > 400)); then
  echo "turned off: $differing pixels differ from the frame before zoom"
  exit 1
fi
echo "taps land on what the magnifier shows in full screen and lens, and off leaves no trace"
