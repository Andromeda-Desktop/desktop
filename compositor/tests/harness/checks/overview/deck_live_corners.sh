#!/usr/bin/env bash
# While the Deck unfolds, the chosen desktop is drawn live. A window that reaches the desktop's bottom corners is
# rounded with them, as the baked card is, instead of poking out of the card's rounded corners.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

cat >> "$ANDROMEDA_CONFIG" <<'EOF'

[layout]
mode = "floating"

[output."HEADLESS-1"]
workspaces = 2

[overview]
style = "deck"
background_blur = false

[animation]
enabled = true
EOF
"$ANDROMEDA" msg config-reload > /dev/null
"$ANDROMEDA" settle > /dev/null

FILL_COLOR=0xFFE04040 "$ANDROMEDA_UNMAP_CLIENT" deck-corner 1280 720 > /dev/null 2>&1 &
await_count 1
"$ANDROMEDA" msg window-toggle-maximize-to-edges > /dev/null
"$ANDROMEDA" settle > /dev/null

readonly SHOT="$ANDROMEDA_RUNTIME_DIR/deck-corner.png"
readonly RED='r > 0.7 && g < 0.4 && b < 0.4'
"$ANDROMEDA" clock-freeze > /dev/null
"$ANDROMEDA" msg overview-open > /dev/null
grim -o HEADLESS-1 "$SHOT"
"$ANDROMEDA" clock-advance 120 > /dev/null
grim -o HEADLESS-1 "$SHOT"

read -r x y w h < <("$ANDROMEDA_PIXEL_PROBE" "$SHOT" bbox "$RED")
((w > 300 && h > 150 && w < 1200)) || { echo "the live desktop card is not drawn mid-open: red box $x $y $w $h"; exit 1; }
corner() { "$ANDROMEDA_PIXEL_PROBE" "$SHOT" count "$RED" "2x2+$1+$2"; }
left=$(corner "$x" $((y + h - 2)))
right=$(corner $((x + w - 2)) $((y + h - 2)))
((left == 0 && right == 0)) || { echo "the window's bottom corners stay square inside the rounded card: $left, $right red pixels of 4"; exit 1; }
echo "a window reaching the live card's corners is rounded with them"
"$ANDROMEDA" clock-resume > /dev/null
"$ANDROMEDA" settle > /dev/null
