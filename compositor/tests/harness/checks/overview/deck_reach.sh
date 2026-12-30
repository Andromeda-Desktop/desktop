#!/usr/bin/env bash
# Deck: a window the cards do not draw is still in reach of the keys. Tab steps on to a window scrolled off its desktop
# and brings it onto the card, and a search finds one there and one on a desktop far down the row.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

cat >> "$ANDROMEDA_CONFIG" <<'EOF'

[output."HEADLESS-1"]
workspaces = 6

[overview]
style = "deck"
background_blur = false

[animation]
enabled = false
EOF
"$ANDROMEDA" msg config-reload > /dev/null
"$ANDROMEDA" settle > /dev/null

readonly K_TAB=15 K_ESC=1 K_F=33 K_A=30 K_R=19 K_O=24 K_N=49 K_E=18
readonly SHOT="$ANDROMEDA_RUNTIME_DIR/deck-reach.png"
key() {
  for code in "$@"; do "$ANDROMEDA_POINTER_CLIENT" 1280 720 tap "$code"; done
  "$ANDROMEDA" settle > /dev/null
}
active() { "$ANDROMEDA" workspaces --json | jq -r '.[] | select(.output == "HEADLESS-1" and .active) | .index'; }
focused() {
  "$ANDROMEDA" windows --json | jq -r --arg ws "HEADLESS-1:$(active)" '[.[] | select(.focused and .workspace == $ws) | .title] | .[0] // "none"'
}
expect() {
  [[ $(active) == "$1" && $(focused) == "$2" ]] || { echo "$3: '$(focused)' on desktop $(active) is selected, expected '$2' on $1"; exit 1; }
}
blue_centre() {
  grim -o HEADLESS-1 "$SHOT"
  "$ANDROMEDA_PIXEL_PROBE" "$SHOT" count 'r < 0.4 && g < 0.4 && b > 0.7' '486x274+397+223'
}
spawn() {
  FILL_COLOR=$2 "$ANDROMEDA_UNMAP_CLIENT" "$1" 700 600 > /dev/null 2>&1 &
  await_count "$3"
}

# Three windows in a row, wider than the screen together: from the last one the first is out of sight.
spawn one 0xFF4040E0 1
spawn two 0xFFE04040 2
spawn three 0xFF40E040 3
"$ANDROMEDA" msg workspace-switch:6 > /dev/null
spawn far 0xFFE0E040 4
"$ANDROMEDA" msg workspace-switch:1 > /dev/null
"$ANDROMEDA" settle > /dev/null
expect 1 three "before the overview"
"$ANDROMEDA" msg overview-open > /dev/null
"$ANDROMEDA" settle > /dev/null
blue=$(blue_centre)
((blue <= 20)) || { echo "the first window is in sight to start with: $blue blue pixels"; exit 1; }

key $K_TAB
expect 1 one "Tab from the last window of the row"
blue=$(blue_centre)
((blue >= 15000)) || { echo "the window Tab selected did not come onto the card: $blue blue pixels"; exit 1; }
key $K_TAB
key $K_TAB
expect 1 three "Tab on to the end of the row"

key $K_O $K_N $K_E
expect 1 one "a search for a window scrolled off its desktop"
key $K_ESC
key $K_F $K_A $K_R
expect 6 far "a search for a window five desktops on"
echo "keys and search reach every window of the Deck"
