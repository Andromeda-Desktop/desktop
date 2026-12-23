#!/usr/bin/env bash
# A window released in the Deck flies back flat over the cards on the overview's return spring: one dropped on no card
# returns to its place on its own desktop's card, one dropped on a card flies into that card, and the card shows the
# window only once it arrived.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

cat >> "$ANDROMEDA_CONFIG" <<'EOF'

[output."HEADLESS-1"]
workspaces = 6

[overview]
style = "deck"
background_blur = false
EOF
"$ANDROMEDA" msg config-reload > /dev/null
"$ANDROMEDA" settle > /dev/null

readonly YELLOW='r > 0.5 && g > 0.5 && b < 0.35'
readonly SHOT="$ANDROMEDA_RUNTIME_DIR/deck-return.png"
yellow() {
  grim -o HEADLESS-1 "$SHOT"
  "$ANDROMEDA_PIXEL_PROBE" "$SHOT" count "$YELLOW" "$1"
}
workspace_of() { "$ANDROMEDA" windows --json | jq -r --arg t "$1" '.[] | select(.title == $t) | .workspace'; }
# The release velocity is a line through the last 100 ms of pointer events in real time: let a window held still rest
# longer, so it is released with no speed.
rest() {
  sleep 0.15 # real time: the release velocity window is measured in input event time
}
finish() {
  for _ in $(seq 20); do
    "$ANDROMEDA" clock-advance 1000 > /dev/null
    timeout 0.3 "$ANDROMEDA" settle > /dev/null 2>&1 && return 0
  done
  echo "the animations never settled"
  return 1
}

FILL_COLOR=0xFFE04040 "$ANDROMEDA_UNMAP_CLIENT" ret-a 700 450 > /dev/null 2>&1 &
await_count 1
"$ANDROMEDA" msg workspace-switch:3 > /dev/null
FILL_COLOR=0xFF40E040 "$ANDROMEDA_UNMAP_CLIENT" ret-c 700 450 > /dev/null 2>&1 &
await_count 2
"$ANDROMEDA" msg workspace-switch:2 > /dev/null
FILL_COLOR=0xFFE0E040 "$ANDROMEDA_UNMAP_CLIENT" ret-b 700 450 > /dev/null 2>&1 &
await_count 3
"$ANDROMEDA" settle > /dev/null
"$ANDROMEDA" msg overview-open > /dev/null
"$ANDROMEDA" settle > /dev/null

# Left of the centre card the window is only on screen as the flat card in flight; its place is inside the centre card.
readonly LEFT_OF_CENTRE='150x200+230+130'
readonly CENTRE='500x300+385+210'
readonly RIGHT_CARD='345x300+915+210'
# Inside the window's release rect on desktop 3's card, where it only is while flying: it ends in the card's right half.
readonly RELEASE_ONLY='90x60+960+370'

"$ANDROMEDA" clock-freeze > /dev/null
pointer_hold 1280 720 move 640 360 press 272 move 650 366 move 900 366 move 356 237 -- release 272
"$ANDROMEDA" clock-advance 16 > /dev/null
rest
held=$(yellow "$LEFT_OF_CENTRE")
((held >= 1500)) || { pointer_release; "$ANDROMEDA" clock-resume > /dev/null; echo "the held window is not drawn at the pointer: $held yellow pixels"; exit 1; }
pointer_release
"$ANDROMEDA" clock-advance 40 > /dev/null
flying=$(yellow "$LEFT_OF_CENTRE")
((flying >= 1000)) || { "$ANDROMEDA" clock-resume > /dev/null; echo "the window dropped on no card did not fly back: $flying yellow pixels left of the centre card 40 ms after the release"; exit 1; }
finish
"$ANDROMEDA" clock-freeze > /dev/null
home=$(yellow "$CENTRE")
away=$(yellow "$LEFT_OF_CENTRE")
"$ANDROMEDA" clock-resume > /dev/null
((home >= 15000)) || { echo "the window did not arrive on its desktop's card: $home yellow pixels in the centre card"; exit 1; }
((away <= 20)) || { echo "the flying window stayed on screen after it arrived: $away yellow pixels left of the centre card"; exit 1; }
[[ $(workspace_of ret-b) == HEADLESS-1:2 ]] || { echo "a drop on no card moved the window to $(workspace_of ret-b)"; exit 1; }

# Released over the card of desktop 3, the window flies into that card.
"$ANDROMEDA" clock-freeze > /dev/null
pointer_hold 1280 720 move 640 360 press 272 move 650 366 move 900 366 move 1065 365 -- release 272
"$ANDROMEDA" clock-advance 16 > /dev/null
rest
pointer_release
"$ANDROMEDA" clock-advance 40 > /dev/null
launched=$(yellow "$RELEASE_ONLY")
((launched >= 1500)) || { "$ANDROMEDA" clock-resume > /dev/null; echo "the window dropped on a card is not in flight over the deck: $launched yellow pixels where it was released"; exit 1; }
finish
"$ANDROMEDA" clock-freeze > /dev/null
arrived=$(yellow "$RIGHT_CARD")
left=$(yellow "$RELEASE_ONLY")
"$ANDROMEDA" clock-resume > /dev/null
((left <= 20)) || { echo "the flying window stayed on screen after it arrived: $left yellow pixels where it was released"; exit 1; }
((arrived >= 2500)) || { echo "the window did not arrive on the card of desktop 3: $arrived yellow pixels"; exit 1; }
[[ $(workspace_of ret-b) == HEADLESS-1:3 ]] || { echo "a drop on the card of desktop 3 left the window on $(workspace_of ret-b)"; exit 1; }
echo "a released window flies flat to its card: $flying yellow px in flight, $home on its card, $arrived on desktop 3"
