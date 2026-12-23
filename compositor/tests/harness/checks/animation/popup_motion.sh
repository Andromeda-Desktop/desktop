#!/usr/bin/env bash
# The compositor opens and closes the popups of clients that draw no popup motion (rulebook P10): a menu grows from its
# anchor corner and fades in, a picture of a closed one shrinks toward it and fades out, a popup that comes over a
# closing one goes on from there, and a popup without a grab only fades.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly CLIENT_LOG="$ANDROMEDA_RUNTIME_DIR/popup-motion.log"
readonly FIFO="$ANDROMEDA_RUNTIME_DIR/popup-motion.fifo"
readonly SHOT="$ANDROMEDA_RUNTIME_DIR/popup-motion.png"
# The popup is EEAA33 over a 5577AA window: red passes blue from about a third of the way in.
readonly POPUP='r > b && g > 0.45'
readonly SOLID='r > 0.92 && b < 0.22'
readonly FULL=$((120 * 80))

cat >> "$ANDROMEDA_CONFIG" <<'EOF'

[animation]
enabled = true
[animation.windows_in]
enabled = false
[colors]
backdrop = "#000000FF"
EOF
"$ANDROMEDA" msg config-reload > /dev/null

mkfifo "$FIFO"
"$ANDROMEDA_POPUP_CLIENT" --popup-on-stdin < "$FIFO" > "$CLIENT_LOG" 2>&1 &
exec {popup_fd}> "$FIFO"
await_lines "$CLIENT_LOG" ready 1
"$ANDROMEDA" settle
"$ANDROMEDA" clock-freeze

mapped=0
closed=0
open_menu() {
  "$ANDROMEDA_POINTER_CLIENT" 1280 720 move 640 360 click 272 > /dev/null
  await_lines "$CLIENT_LOG" popup-mapped $((++mapped))
}
toggle_popup() { echo popup >&"$popup_fd"; }
close_popup() {
  toggle_popup
  await_lines "$CLIENT_LOG" popup-closed $((++closed))
}
count() {
  grim "$SHOT"
  "$ANDROMEDA_PIXEL_PROBE" "$SHOT" count "$1"
}
bbox() {
  grim "$SHOT"
  "$ANDROMEDA_PIXEL_PROBE" "$SHOT" bbox "$1"
}

open_menu
"$ANDROMEDA" clock-advance 45
read -r mid_x mid_y mid_w mid_h < <(bbox "$POPUP")
solid=$(count "$SOLID")
"$ANDROMEDA" clock-advance 1000
read -r x y w h < <(bbox "$POPUP")
if ((w != 120 || h != 80 || $(count "$SOLID") != FULL)); then
  echo "the open menu is not at rest: $x,$y ${w}x$h"
  exit 1
fi
if ((mid_x != x || mid_y != y || mid_w <= 110 || mid_w >= 120 || mid_h <= 73 || mid_h >= 80 || solid != 0)); then
  echo "the menu did not grow from its corner while it faded in: $mid_x,$mid_y ${mid_w}x$mid_h, $solid solid pixels"
  exit 1
fi

close_popup
if (($(count "$SOLID") != FULL)); then
  echo "the closed menu vanished before its way out"
  exit 1
fi
"$ANDROMEDA" clock-advance 25
read -r out_x out_y out_w out_h < <(bbox "$POPUP")
if ((out_x != x || out_y != y || out_w >= 120 || out_w <= 114 || $(count "$SOLID") != 0)); then
  echo "the closed menu did not shrink and fade toward its corner: $out_x,$out_y ${out_w}x$out_h"
  exit 1
fi

# A menu that opens over the closing one starts from what shows, not from nothing.
open_menu
if (($(count "$POPUP") < FULL * 8 / 10)); then
  echo "a menu opened over a closing one started over: $(count "$POPUP") pixels"
  exit 1
fi
"$ANDROMEDA" clock-advance 1000
if (($(count "$SOLID") != FULL)); then
  echo "the reopened menu is not at rest"
  exit 1
fi
close_popup
"$ANDROMEDA" clock-advance 1000
if (($(count "$POPUP") != 0)); then
  echo "the closed menu left $(count "$POPUP") pixels"
  exit 1
fi

toggle_popup
await_lines "$CLIENT_LOG" popup-mapped $((++mapped))
"$ANDROMEDA" clock-advance 45
read -r mid_x mid_y mid_w mid_h < <(bbox "$POPUP")
if ((mid_x != x || mid_y != y || mid_w != 120 || mid_h != 80 || $(count "$SOLID") != 0)); then
  echo "a popup without a grab did not fade in at its size: $mid_x,$mid_y ${mid_w}x$mid_h"
  exit 1
fi
echo "third-party popups grow, return and take over from each other"
