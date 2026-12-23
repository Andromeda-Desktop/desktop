#!/usr/bin/env bash
# harness: outputs=2
# A window dragged onto a monitor that shows a fullscreen window stays visible over it.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

printf '[animation]\nenabled = false\n[input.focus]\nfollows_mouse = false\n' >> "$ANDROMEDA_CONFIG"
"$ANDROMEDA" msg config-reload > /dev/null
left() { "$ANDROMEDA" outputs | awk -v n="$1" '$1 == n {f = 1; next} f && /Position:/ {split($2, p, ","); print p[1]; exit}'; }
readonly HOME_X=$(left HEADLESS-1) GAME_X=$(left HEADLESS-2) SHOT="$ANDROMEDA_RUNTIME_DIR/shot.png"
open_on() {
  "$ANDROMEDA_POINTER_CLIENT" 2560 720 move $(($2 + 640)) 360 mod none
  FILL_COLOR=$3 FOLLOW_CONFIGURES=1 "$ANDROMEDA_UNMAP_CLIENT" "$1" 400 300 > "$ANDROMEDA_RUNTIME_DIR/$1.log" 2>&1 &
  await_events "$ANDROMEDA_RUNTIME_DIR/$1.log" mapped 1
}
open_on game "$GAME_X" 0xFFFF0000
"$ANDROMEDA" msg window-toggle-fullscreen > /dev/null
open_on carried "$HOME_X" 0xFF00FF00
"$ANDROMEDA" settle
[[ $("$ANDROMEDA" windows --json | jq -r 'sort_by(.title) | map(.output) | join(" ")') == "HEADLESS-1 HEADLESS-2" ]] \
  || { echo "setup: the windows did not open on their own monitors"; exit 1; }

pointer_hold 2560 720 move $((HOME_X + 640)) 360 mod logo press 272 move $((HOME_X + 700)) 380 \
  move $((GAME_X + 640)) 360 -- release 272 mod none
"$ANDROMEDA" settle
grim -o HEADLESS-2 "$SHOT"
shown=$("$ANDROMEDA_PIXEL_PROBE" "$SHOT" count 'g > 0.6 && r < 0.3 && b < 0.3')
pointer_release
if ((shown < 50000)); then
  echo "the dragged window shows $shown pixels over the fullscreen window"
  exit 1
fi
