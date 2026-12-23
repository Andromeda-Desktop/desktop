#!/usr/bin/env bash
# The Deck's window selection holds the centre card's windows: Tab steps them in reading order without leaving the
# desktop, the selected window carries the accent ring on the card, Enter enters it, and Left and Right glide the row
# (a filter included) and select the first window of the desktop that arrives, or none.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

cat >> "$ANDROMEDA_CONFIG" <<'EOF'

[layout]
mode = "floating"

[output."HEADLESS-1"]
workspaces = 3

[appearance.shadow]
enabled = false

[overview]
style = "deck"
background_blur = false

[animation]
enabled = false
EOF
"$ANDROMEDA" msg config-reload > /dev/null
"$ANDROMEDA" settle > /dev/null

readonly K_TAB=15 K_ENTER=28 K_LEFT=105 K_RIGHT=106 K_DOWN=108
readonly K_A=30 K_L=38 K_P=25 K_H=35
readonly RED='r > 0.7 && g < 0.4 && b < 0.4'
readonly GREEN='r < 0.4 && g > 0.7 && b < 0.4'
readonly CYAN='r < 0.4 && g > 0.8 && b > 0.8'
readonly MAGENTA='r > 0.8 && g < 0.4 && b > 0.8'
readonly RING='r > 0.3 && r < 0.46 && g > 0.28 && g < 0.42 && b > 0.9'
readonly SHOT="$ANDROMEDA_RUNTIME_DIR/deck-select.png"
pointer() { "$ANDROMEDA_POINTER_CLIENT" 1280 720 "$@"; }
key() { pointer tap "$1"; "$ANDROMEDA" settle > /dev/null; }
active() { "$ANDROMEDA" workspaces --json | jq -r '.[] | select(.output == "HEADLESS-1" and .active) | .index'; }
# Every desktop keeps a focused window of its own: the selection is the centre desktop's.
focused_title() {
  "$ANDROMEDA" windows --json | jq -r --arg ws "HEADLESS-1:$(active)" '[.[] | select(.focused and .workspace == $ws) | .title] | .[0] // "none"'
}
id_of() { "$ANDROMEDA" windows --json | jq -r --arg title "$1" '.[] | select(.title == $title) | .id'; }
expect() {
  [[ $(focused_title) == "$1" ]] || { echo "$3: '$(focused_title)' is selected, expected $1"; exit 1; }
  [[ $(active) == "$2" ]] || { echo "$3: desktop $(active) is active, expected $2"; exit 1; }
}
# The ring's box encloses the window's pixels by a thin margin, the decorated edge and the gap under the ring.
expect_ring_around() {
  grim -o HEADLESS-1 "$SHOT"
  (($("$ANDROMEDA_PIXEL_PROBE" "$SHOT" count "$RING") >= kStray)) || { echo "$2: no ring around the window"; exit 1; }
  read -r ring_x ring_y ring_w ring_h < <("$ANDROMEDA_PIXEL_PROBE" "$SHOT" bbox "$RING")
  read -r win_x win_y win_w win_h < <("$ANDROMEDA_PIXEL_PROBE" "$SHOT" bbox "$1")
  ((ring_w > 0 && win_w > 0)) || { echo "$2: no ring (${ring_w}px wide) around the window (${win_w}px wide)"; exit 1; }
  local left=$((win_x - ring_x)) top=$((win_y - ring_y))
  local right=$((ring_x + ring_w - win_x - win_w)) bottom=$((ring_y + ring_h - win_y - win_h))
  for margin in "$left" "$right" "$bottom"; do
    ((margin >= 2 && margin <= 14)) || { echo "$2: the ring stands $left/$right/$top/$bottom px off the window (left/right/top/bottom)"; exit 1; }
  done
  # The title bar sits above the window's pixels.
  ((top >= 2 && top <= 14 + 40)) || { echo "$2: the ring stands $top px above the window"; exit 1; }
}
# The focused window's title bar has an accent dot of its own: fewer pixels than this are not a ring.
readonly kStray=60
ring_count() {
  grim -o HEADLESS-1 "$SHOT"
  "$ANDROMEDA_PIXEL_PROBE" "$SHOT" count "$RING"
}

# Desktop 2 holds three windows, two in a row and one below; desktop 3 two, the later one focused; desktop 1 one.
spawn() {
  FILL_COLOR=$2 "$ANDROMEDA_UNMAP_CLIENT" "$1" 300 200 > /dev/null 2>&1 &
  await_count "$3"
}
"$ANDROMEDA" msg workspace-switch:1 > /dev/null
spawn deck-echo 0xFFE040E0 1
"$ANDROMEDA" msg workspace-switch:3 > /dev/null
spawn deck-delta 0xFF40E0E0 2
spawn deck-delta-late 0xFFE09040 3
"$ANDROMEDA" msg "window-move-to:top_left/100/100/$(id_of deck-delta)" > /dev/null
"$ANDROMEDA" msg "window-move-to:top_left/600/300/$(id_of deck-delta-late)" > /dev/null
"$ANDROMEDA" msg workspace-switch:2 > /dev/null
spawn deck-alpha 0xFFE04040 4
spawn deck-beta 0xFF40E040 5
spawn deck-gamma 0xFFE0E040 6
"$ANDROMEDA" msg "window-move-to:top_left/100/100/$(id_of deck-alpha)" > /dev/null
"$ANDROMEDA" msg "window-move-to:top_left/700/100/$(id_of deck-beta)" > /dev/null
"$ANDROMEDA" msg "window-move-to:top_left/400/420/$(id_of deck-gamma)" > /dev/null
"$ANDROMEDA" msg "window-focus:$(id_of deck-gamma)" > /dev/null
"$ANDROMEDA" settle > /dev/null
"$ANDROMEDA" msg overview-open > /dev/null
"$ANDROMEDA" settle > /dev/null

((($(ring_count)) < kStray)) || { echo "the ring shows before any key"; exit 1; }

# Tab walks the centre card's windows in reading order and wraps inside it: the last window's next is the first, not a
# window of another desktop.
key $K_TAB
expect deck-alpha 2 "Tab from the last window"
expect_ring_around "$RED" "the first window"
key $K_TAB
expect deck-beta 2 "the second Tab"
expect_ring_around "$GREEN" "the second window"
key $K_TAB
expect deck-gamma 2 "the third Tab"
key $K_TAB
expect deck-alpha 2 "Tab past the last window"
pointer mod shift tap $K_TAB mod none
"$ANDROMEDA" settle > /dev/null
expect deck-gamma 2 "Shift+Tab from the first window"
key $K_DOWN
expect deck-gamma 2 "Down from the last row"
key $K_TAB
key $K_DOWN
expect deck-gamma 2 "Down from the first window"
pointer mod shift tap $K_TAB mod none
"$ANDROMEDA" settle > /dev/null
expect deck-beta 2 "Shift+Tab from the last window"

# Enter enters the selected window.
key $K_ENTER
expect deck-beta 2 "Enter on the second window"
green=$(grim -o HEADLESS-1 "$SHOT" && "$ANDROMEDA_PIXEL_PROBE" "$SHOT" count "$GREEN")
((green >= 40000)) || { echo "Enter left the overview without the selected window in front: $green green pixels"; exit 1; }

# Right glides to the next desktop and selects its window; a desktop with no window beyond it leaves none.
"$ANDROMEDA" msg overview-open > /dev/null
"$ANDROMEDA" settle > /dev/null
key $K_RIGHT
expect deck-delta 3 "Right"
expect_ring_around "$CYAN" "the window of the desktop that arrived"
key $K_RIGHT
expect deck-delta 3 "Right at the last desktop"
key $K_LEFT
key $K_LEFT
expect deck-echo 1 "Left twice"
expect_ring_around "$MAGENTA" "the window of the first desktop"

# A filter does not stop the glide: with only the first desktop's window left in the filter, Right glides on and the
# desktop that arrives has nothing selected.
key $K_RIGHT
for code in $K_A $K_L $K_P $K_H $K_A; do key "$code"; done
expect deck-alpha 2 "filtering for alpha"
key $K_RIGHT
[[ $(active) == 3 ]] || { echo "Right under a filter left desktop $(active) in the centre, expected 3"; exit 1; }
((($(ring_count)) < kStray)) || { echo "the ring marks a window that the filter hides, on the desktop that arrived"; exit 1; }
echo "the Deck selects the centre card's windows, rings the selected one and glides under a filter"
