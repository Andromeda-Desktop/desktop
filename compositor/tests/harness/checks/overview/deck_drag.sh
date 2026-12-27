#!/usr/bin/env bash
# Dragging a window in the Deck: the card under the pointer (unprojected through its tilt) gets the accent ring, a
# drop on it moves the window to that desktop, and a drop on the empty trapezoid corner beside a card moves nothing. A
# drop bakes no more cards than the one the window lands on and damages nothing beside the cards it touches.
# harness: frame-log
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

readonly ACCENT='r > 0.3 && r < 0.46 && g > 0.28 && g < 0.42 && b > 0.9'
readonly SHOT="$ANDROMEDA_RUNTIME_DIR/deck-drag.png"
accent() {
  grim -o HEADLESS-1 "$SHOT"
  "$ANDROMEDA_PIXEL_PROBE" "$SHOT" count "$ACCENT" "$1"
}
# The accent at a quarter alpha over the black wallpaper: the halo around the ring.
readonly HALO='r > 0.05 && r < 0.15 && g > 0.05 && g < 0.14 && b > 0.17 && b < 0.30'
halo() {
  grim -o HEADLESS-1 "$SHOT"
  "$ANDROMEDA_PIXEL_PROBE" "$SHOT" count "$HALO" "$1"
}
workspace_of() { "$ANDROMEDA" windows --json | jq -r --arg t "$1" '.[] | select(.title == $t) | .workspace'; }

FILL_COLOR=0xFFE04040 "$ANDROMEDA_UNMAP_CLIENT" drag-a 700 450 > /dev/null 2>&1 &
await_count 1
"$ANDROMEDA" msg workspace-switch:3 > /dev/null
FILL_COLOR=0xFF40E040 "$ANDROMEDA_UNMAP_CLIENT" drag-c 700 450 > /dev/null 2>&1 &
await_count 2
"$ANDROMEDA" msg workspace-switch:2 > /dev/null
FILL_COLOR=0xFFE0E040 "$ANDROMEDA_UNMAP_CLIENT" drag-b 700 450 > /dev/null 2>&1 &
await_count 3
"$ANDROMEDA" settle > /dev/null
"$ANDROMEDA" msg overview-open > /dev/null
"$ANDROMEDA" settle > /dev/null

[[ $(accent '1280x720+0+0') -le 20 ]] || { echo "an accent ring is drawn before any drag"; exit 1; }

# Held over the card of desktop 3, then moved to the corner beside desktop 1's card and released there.
pointer_hold 1280 720 move 640 360 press 272 move 650 366 move 900 366 move 1065 365 -- move 356 237 mark over-corner hold release 272
ring=$(accent '300x420+980+150')
((ring >= 400)) || { pointer_release; echo "the card under the dragged window has no accent ring: $ring accent pixels"; exit 1; }
other=$(accent '300x420+0+150')
((other <= 20)) || { pointer_release; echo "a card the pointer is not over has the accent ring: $other accent pixels"; exit 1; }
halo=$(halo '365x300+915+150')
((halo >= 600)) || { pointer_release; echo "the ring has no halo around it: $halo halo pixels"; exit 1; }
halo_other=$(halo '915x720+0+0')
((halo_other <= 20)) || { pointer_release; echo "a card the pointer is not over has a halo: $halo_other halo pixels"; exit 1; }
pointer_step over-corner
"$ANDROMEDA" settle > /dev/null
ring=$(accent '1280x720+0+0')
((ring <= 20)) || { pointer_release; echo "the accent ring stayed on with the pointer over the empty corner: $ring accent pixels"; exit 1; }
halo=$(halo '1280x720+0+0')
((halo <= 20)) || { pointer_release; echo "the halo stayed on with the pointer over the empty corner: $halo halo pixels"; exit 1; }
pointer_release
"$ANDROMEDA" settle > /dev/null
[[ $(workspace_of drag-b) == HEADLESS-1:2 ]] || { echo "a drop on the empty corner moved the window to $(workspace_of drag-b)"; exit 1; }

# The same drag released over the card of desktop 3 moves the window there. The frame log trails by its ring depth, so
# idle frames (the clock advancing with nothing animating) come before the release, to leave the frame built just
# before it free of earlier work, and after it, to write the log out. The release's bakes are counted on the frame
# built when it came in: the last one that started before it.
idle_frames() {
  "$ANDROMEDA" clock-freeze > /dev/null
  for _ in $(seq 5); do "$ANDROMEDA" clock-advance 16 > /dev/null; done
  "$ANDROMEDA" clock-resume > /dev/null
}
readonly LEFT_CARD_EDGE=370
# A frame repaints what its buffer missed since it was last on screen: the small moves draw frames until every buffer
# has the drag's way there.
small_moves=()
for _ in $(seq 6); do small_moves+=(move 1066 365 pause 40 move 1065 365 pause 40); done
pointer_hold 1280 720 move 640 360 press 272 move 650 366 move 900 366 move 1065 365 "${small_moves[@]}" -- release 272
"$ANDROMEDA" settle > /dev/null
idle_frames
t0=$(python3 -I -c 'import time; print(time.monotonic_ns())')
pointer_release
"$ANDROMEDA" settle > /dev/null
idle_frames
[[ $(workspace_of drag-b) == HEADLESS-1:3 ]] || { echo "a drop on the card of desktop 3 left the window on $(workspace_of drag-b)"; exit 1; }
read -r bakes damaged left < <(awk -v t0="$t0" '
  $2 == "HEADLESS-1" { start[++n] = $1; baked[n] = $24; px[n] = $16; x[n] = $17 }
  END {
    first = 1
    for (i = 1; i <= n; i++) if (start[i] <= t0) first = i
    for (i = first; i <= n; i++) bakes += baked[i]
    for (i = first + 1; i <= n; i++) if (px[i] > 0) { damaged++; if (damaged == 1 || x[i] < left) left = x[i] }
    print bakes + 0, damaged + 0, left + 0
  }' "$ANDROMEDA_FRAME_LOG")
((damaged >= 1)) || { echo "no frame was logged for the drop"; exit 1; }
((bakes >= 1)) || { echo "a drop onto desktop 3 baked no card"; exit 1; }
((bakes <= 2)) || { echo "a drop onto desktop 3 rendered $bakes card bakes, more than the card the window lands on needs"; exit 1; }
((left >= LEFT_CARD_EDGE)) || { echo "a drop onto desktop 3 damaged from x=$left, into the card of desktop 1"; exit 1; }
echo "a drag rings the card under the pointer and drops onto it: $bakes bakes, damage from x=$left"
