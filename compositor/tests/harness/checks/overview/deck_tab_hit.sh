#!/usr/bin/env bash
# The tab bar of a window on a Deck card answers to the card as drawn: a press where the bar sits in the desktop's own
# coordinates, but where the slanted card shows something else, hits nothing; a click on a side card's hidden tab glides
# that desktop to the centre; a click on the centre card's hidden tab enters that desktop on that tab.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

cat >> "$ANDROMEDA_CONFIG" <<'EOF'

[output."HEADLESS-1"]
workspaces = 3

[overview]
style = "deck"
background_blur = false

[animation]
enabled = false

[appearance.shadow]
enabled = false

[appearance.tab_bar]
style = "indicator"
height = 24

[colors.tab_bar]
background = "#202020FF"
active = "#FF00FFFF"
active_unfocused = "#FF00FFFF"
EOF
"$ANDROMEDA" msg config-reload > /dev/null
"$ANDROMEDA" settle > /dev/null

# The shown tab's slot is the only magenta on screen.
readonly MAGENTA='r > 0.9 && g < 0.1 && b > 0.9'
readonly SHOT="$ANDROMEDA_RUNTIME_DIR/deck-tab-hit.png"
active() { "$ANDROMEDA" workspaces --json | jq -r '.[] | select(.output == "HEADLESS-1" and .active) | .index'; }
focused_title() { "$ANDROMEDA" windows --json | jq -r '.[] | select(.focused) | .title'; }
click() { "$ANDROMEDA_POINTER_CLIENT" 1280 720 move "$1" "$2" click 272; "$ANDROMEDA" settle > /dev/null; }

RESIZE_FILL_COLOR=0xFFFF0000 "$ANDROMEDA_UNMAP_CLIENT" tab-red 600 400 > /dev/null 2>&1 &
await_count 1
RESIZE_FILL_COLOR=0xFF0000FF "$ANDROMEDA_UNMAP_CLIENT" tab-blue 600 400 > /dev/null 2>&1 &
await_count 2
"$ANDROMEDA" msg window-consume-left > /dev/null
"$ANDROMEDA" msg column-toggle-tabbed > /dev/null
"$ANDROMEDA" settle > /dev/null
shown=$(focused_title)
case $shown in
  tab-red) hidden=tab-blue shown_color='r > 0.9 && g < 0.1 && b < 0.1' ;;
  tab-blue) hidden=tab-red shown_color='b > 0.9 && r < 0.1 && g < 0.1' ;;
  *) echo "no tab of the group holds focus (focused: '$shown')"; exit 1 ;;
esac

# The bar's place on the desktop itself, which is where a card baked at scale 1 holds it.
grim -o HEADLESS-1 "$SHOT"
read -r slot_x slot_y slot_w slot_h < <("$ANDROMEDA_PIXEL_PROBE" "$SHOT" blob "$MAGENTA")
read -r win_x _ win_w _ < <("$ANDROMEDA_PIXEL_PROBE" "$SHOT" bbox "$shown_color")
((slot_w > 0 && win_w > 0)) || { echo "the tab group shows no tab bar (slot ${slot_w}px, window ${win_w}px)"; exit 1; }
# Two tabs split the bar: the hidden tab's slot is the half the shown slot does not cover.
hidden_point() {
  local x=$1 y=$2 w=$3 slot=$4
  if ((slot < x + w / 2)); then echo "$((x + w * 3 / 4))"; else echo "$((x + w / 4))"; fi
}
desk_x=$(hidden_point "$win_x" "$slot_y" "$win_w" $((slot_x + slot_w / 2)))
desk_y=$((slot_y + slot_h / 2))

"$ANDROMEDA" msg workspace-switch:2 > /dev/null
"$ANDROMEDA" settle > /dev/null
"$ANDROMEDA" msg overview-open > /dev/null
"$ANDROMEDA" settle > /dev/null

click "$desk_x" "$desk_y"
[[ $(active) == 2 ]] || { echo "a press at ${desk_x},${desk_y}, the bar's place in the desktop, glided to desktop $(active)"; exit 1; }
[[ $(focused_title) == "$shown" ]] || { echo "a press at ${desk_x},${desk_y}, the bar's place in the desktop, focused '$(focused_title)'"; exit 1; }

# The card drawn at the left: its hidden tab's slot, found on the screen as the pointer sees it.
slot_of() {
  grim -o HEADLESS-1 "$SHOT"
  read -r slot_x slot_y slot_w slot_h < <("$ANDROMEDA_PIXEL_PROBE" "$SHOT" blob "$MAGENTA")
  read -r win_x _ win_w _ < <("$ANDROMEDA_PIXEL_PROBE" "$SHOT" bbox "$shown_color")
  ((slot_w > 0 && win_w > 0)) || { echo "$1 shows no tab bar (slot ${slot_w}px, window ${win_w}px)" >&2; return 1; }
  echo "$(hidden_point "$win_x" "$slot_y" "$win_w" $((slot_x + slot_w / 2))) $((slot_y + slot_h / 2))"
}
read -r x y < <(slot_of "the left card")
click "$x" "$y"
[[ $(active) == 1 ]] || { echo "a click on the left card's hidden tab at ${x},${y} left desktop $(active) active"; exit 1; }
grim -o HEADLESS-1 "$SHOT"
[[ $("$ANDROMEDA_PIXEL_PROBE" "$SHOT" count "$MAGENTA") -gt 0 ]] || { echo "the overview closed on a click on a side card's tab"; exit 1; }

read -r x y < <(slot_of "the centre card")
click "$x" "$y"
[[ $(active) == 1 ]] || { echo "a click on the centre card's hidden tab left desktop $(active) active"; exit 1; }
[[ $(focused_title) == "$hidden" ]] || { echo "a click on the centre card's hidden tab at ${x},${y} left focus on '$(focused_title)', expected $hidden"; exit 1; }
echo "a Deck card's tab bar answers where the card is drawn"
