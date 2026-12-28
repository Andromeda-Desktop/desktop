#!/usr/bin/env bash
# Deck: the window under the pointer on the centre card shows its title and its close button, a click on the button
# closes it, and no window of a side card or away from the pointer shows either.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

cat >> "$ANDROMEDA_CONFIG" <<'EOF'

[layout]
mode = "floating"

[output."HEADLESS-1"]
workspaces = 3

[overview]
style = "deck"
background_blur = false
workspace_wallpaper = false

[animation]
enabled = false
EOF
"$ANDROMEDA" msg config-reload > /dev/null
"$ANDROMEDA" settle > /dev/null

readonly SHOT="$ANDROMEDA_RUNTIME_DIR/deck-labels.png"
readonly BLUE='b > 0.9 && r < 0.1 && g < 0.1'
readonly GREEN='g > 0.9 && r < 0.1 && b < 0.1'
readonly LIGHT='r > 0.7 && g > 0.7 && b > 0.7'
# The danger token, #d93025.
readonly RED='r > 0.82 && r < 0.88 && g > 0.15 && g < 0.22 && b > 0.11 && b < 0.18'
pointer() { "$ANDROMEDA_POINTER_CLIENT" 1280 720 "$@"; "$ANDROMEDA" settle > /dev/null; }
count() {
  grim -o HEADLESS-1 "$SHOT"
  "$ANDROMEDA_PIXEL_PROBE" "$SHOT" count "$1" "$2"
}
box() {
  grim -o HEADLESS-1 "$SHOT"
  "$ANDROMEDA_PIXEL_PROBE" "$SHOT" bbox "$1"
}

FILL_COLOR=0xFF0000FF "$ANDROMEDA_UNMAP_CLIENT" labels-blue 700 450 > /dev/null 2>&1 &
await_count 1
"$ANDROMEDA" msg workspace-switch:2 > /dev/null
FILL_COLOR=0xFF00FF00 "$ANDROMEDA_UNMAP_CLIENT" labels-green 700 450 > /dev/null 2>&1 &
await_count 2
"$ANDROMEDA" msg workspace-switch:1 > /dev/null
pointer move 640 20
"$ANDROMEDA" msg overview-open > /dev/null
"$ANDROMEDA" settle > /dev/null

read -r x y w h < <(box "$BLUE")
((w > 100)) || { echo "the blue window is not on the centre card ($w px wide)"; exit 1; }
# The button is 24 px, centred 4 px inside the card's top-right corner; the title sits along the window's bottom edge.
cx=$((x + w - 4)) cy=$((y + 4))
button="24x24+$((cx - 12))+$((cy - 12))"
title="${w}x40+${x}+$((y + h - 10))"
idle=$(count "$LIGHT" "$button")
named=$(count "$LIGHT" "$title")
((idle == 0 && named <= 5)) || { echo "labels show with no pointer on the window: $idle light pixels at the button, $named at the title"; exit 1; }

pointer move $((x + w / 2)) $((y + h / 2))
hovered=$(count "$LIGHT" "$button")
((hovered >= 5)) || { echo "the window under the pointer shows no close button ($hovered light pixels)"; exit 1; }
named=$(count "$LIGHT" "$title")
((named >= 30)) || { echo "the window under the pointer shows no title ($named light pixels)"; exit 1; }

# A side card is turned away: its window carries no button.
read -r gx gy gw gh < <(box "$GREEN")
pointer move $((gx + gw / 2)) $((gy + gh / 2))
side=$(count "$LIGHT" "$((gw + 24))x40+$((gx - 12))+$((gy - 20))")
((side <= 5)) || { echo "a side card's window shows a close button ($side light pixels)"; exit 1; }

pointer move $((x + w / 2)) $((y + h / 2)) move "$cx" "$cy"
hot=$(count "$RED" "$button")
((hot >= 100)) || { echo "the close button does not turn red under the pointer ($hot red pixels)"; exit 1; }
pointer click 272
await_count 1
"$ANDROMEDA" settle > /dev/null
grim -o HEADLESS-1 "$SHOT"
[[ $("$ANDROMEDA" windows --json | jq -r '.[].title') == labels-green ]] || { echo "the button closed another window"; exit 1; }
echo "the window under the pointer on the centre card is named and closes"
