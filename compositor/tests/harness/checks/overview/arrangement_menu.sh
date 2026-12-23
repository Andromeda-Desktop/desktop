#!/usr/bin/env bash
# The Strip row name's layout chip opens the arrangement menu; a click on a row switches that workspace's arrangement and
# closes the menu, and a click outside only closes it (OV8).
set -euo pipefail

readonly BTN_LEFT=272
readonly OUTPUT_W=1280
readonly OUTPUT_H=720
readonly POINTER="${ANDROMEDA_POINTER_CLIENT:-./build-debug/tests/pointer-client}"
IMAGE="$ANDROMEDA_RUNTIME_DIR/arrangement_menu.png"

pointer() {
  "$POINTER" "$OUTPUT_W" "$OUTPUT_H" "$@"
}

# The chrome takes its ink and fills from the scheme tokens (dark here): the chip is found by its thin fill, the menu,
# which is clear glass, by the ink of its rows.
cat >> "$ANDROMEDA_CONFIG" <<'EOF2'

[layout]
mode = "scrolling"

[overview]
style = "strip"
background_blur = false
workspace_wallpaper = false
titles = "hover"

[animation]
enabled = false
EOF2
"$ANDROMEDA" msg config-reload > /dev/null

FILL_COLOR=0xFF203040 "$ANDROMEDA_UNMAP_CLIENT" menu-a 500 400 > /dev/null 2>&1 &
for _ in $(seq 60); do
  [[ $("$ANDROMEDA" windows --json | jq 'length') -eq 1 ]] && break
  sleep 0.05
done
"$ANDROMEDA" settle
"$ANDROMEDA" msg overview-open > /dev/null
"$ANDROMEDA" settle

layout() { "$ANDROMEDA" workspaces --json | jq -r '.[] | select(.active) | .layout'; }
ink='r > 0.8 && g > 0.8 && b > 0.8'
thin='r > 0.08 && r < 0.2 && b > r'
# The menu starts 6 px under the chip: 4 px pad, 24 px header, then four rows of 44 px. The text of its rows is the only
# label ink inside the row frame there: the window cards are 0xFF203040 and carry no title.
menu_text() { "$ANDROMEDA_PIXEL_PROBE" "$IMAGE" bbox "$ink" "300x176+$((mx + 60))+$((my + 4 + 24))"; }
# Height the text of the rows spans; 0 when the menu is closed.
menu_height() {
  grim -o HEADLESS-1 "$IMAGE"
  menu_text | awk '{print $4}'
}

grim -o HEADLESS-1 "$IMAGE"
# The row frame is the largest patch of label ink; the chip is the thin-fill capsule just above its top edge.
read -r _ fy _ _ < <("$ANDROMEDA_PIXEL_PROBE" "$IMAGE" blob "$ink" "500x120+150+60")
read -r cx cy cw ch < <("$ANDROMEDA_PIXEL_PROBE" "$IMAGE" blob "$thin" "500x40+150+$((fy - 40))")
if ((cw == 0)); then
  echo "no layout chip on the Strip row name"
  exit 1
fi
mx=$cx
my=$((cy + ch + 6))
(($(menu_height) == 0)) || { echo "label ink shows where the menu opens before it is open"; exit 1; }
pointer move $((cx + cw / 2)) $((cy + ch / 2)) click "$BTN_LEFT"
"$ANDROMEDA" settle
grim -o HEADLESS-1 "$IMAGE"
read -r _ _ tw th < <(menu_text)
# Text in the first and the last row, and none past the menu's 280 px.
if ((th < 3 * 44 || tw > 280 - 60)); then
  echo "clicking the chip did not open the menu (the text of its rows spans ${tw}x${th})"
  exit 1
fi

# A press outside the menu closes it and changes nothing.
pointer move $((OUTPUT_W - 40)) $((OUTPUT_H - 40)) click "$BTN_LEFT"
"$ANDROMEDA" settle
(($(menu_height) == 0)) || { echo "a click outside left the menu open"; exit 1; }
[[ $(layout) == scrolling ]] || { echo "a click outside changed the arrangement to $(layout)"; exit 1; }

# The fourth row is Main + Stack.
pointer move $((cx + cw / 2)) $((cy + ch / 2)) click "$BTN_LEFT"
"$ANDROMEDA" settle
pointer move $((mx + 60)) $((my + 4 + 24 + 3 * 44 + 22)) click "$BTN_LEFT"
"$ANDROMEDA" settle
[[ $(layout) == master ]] || { echo "picking Main + Stack set the arrangement to $(layout)"; exit 1; }
pointer move $((OUTPUT_W - 40)) $((OUTPUT_H - 40))
(($(menu_height) == 0)) || { echo "the menu stayed open after a pick"; exit 1; }
echo "the chip opens the arrangement menu; a row switches the arrangement, a click outside only closes it"
