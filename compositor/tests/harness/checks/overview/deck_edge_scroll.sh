#!/usr/bin/env bash
# Deck: a window held at the left or right edge glides the row to the next desktop and on while it is held, up to the
# last one, where the edge goes dark. A drop lands on the desktop that arrived, with animations on and off.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

cat >> "$ANDROMEDA_CONFIG" <<'EOF'

[output."HEADLESS-1"]
workspaces = 3

[overview]
style = "deck"
background_blur = false
EOF
"$ANDROMEDA" msg config-reload > /dev/null
"$ANDROMEDA" settle > /dev/null

readonly SHOT="$ANDROMEDA_RUNTIME_DIR/deck-edge.png"
readonly ACCENT='r > 0.3 && r < 0.46 && g > 0.28 && g < 0.42 && b > 0.9'
active() { "$ANDROMEDA" workspaces --json | jq -r '.[] | select(.output == "HEADLESS-1" and .active) | .index'; }
_active_is() { [[ $(active) == "$1" ]]; }
await_desktop() {
  await_until "$AWAIT_TRIES" "$AWAIT_STEP" _active_is "$1" || { echo "$2: desktop $(active) is active, expected $1"; exit 1; }
}
workspace_of() { "$ANDROMEDA" windows --json | jq -r --arg t "$1" '.[] | select(.title == $t) | .workspace'; }
expect_on() {
  [[ $(workspace_of edge-b) == "HEADLESS-1:$1" ]] || { echo "$2 left the window on $(workspace_of edge-b)"; exit 1; }
}
# The glow along the right edge, clear of the cards above and below them.
edge_glow() {
  grim -o HEADLESS-1 "$SHOT"
  "$ANDROMEDA_PIXEL_PROBE" "$SHOT" count "$ACCENT" '72x120+1208+0'
}

FILL_COLOR=0xFFE04040 "$ANDROMEDA_UNMAP_CLIENT" edge-a 500 450 > /dev/null 2>&1 &
await_count 1
FILL_COLOR=0xFFE0E040 "$ANDROMEDA_UNMAP_CLIENT" edge-b 500 450 > /dev/null 2>&1 &
await_count 2
"$ANDROMEDA" settle > /dev/null

for animated in true false; do
  printf '\n[animation]\nenabled = %s\n' "$animated" > "$ANDROMEDA_RUNTIME_DIR/animation.toml"
  sed -i '/^\[animation\]$/,$d' "$ANDROMEDA_CONFIG"
  cat "$ANDROMEDA_RUNTIME_DIR/animation.toml" >> "$ANDROMEDA_CONFIG"
  "$ANDROMEDA" msg config-reload > /dev/null
  "$ANDROMEDA" msg workspace-switch:1 > /dev/null
  "$ANDROMEDA" settle > /dev/null
  "$ANDROMEDA" msg overview-open > /dev/null
  "$ANDROMEDA" settle > /dev/null
  grim -o HEADLESS-1 "$SHOT"
  read -r x y w h < <("$ANDROMEDA_PIXEL_PROBE" "$SHOT" bbox 'r > 0.7 && g > 0.7 && b < 0.4')
  ((w > 40)) || { echo "the window to drag is not on the centre card ($w px wide)"; exit 1; }
  x=$((x + w / 2)) y=$((y + h / 2))

  # Held at the right edge, the row runs to the last desktop and stops there; held at the left edge it runs back.
  pointer_hold 1280 720 move "$x" "$y" press 272 move $((x + 20)) "$y" move 1000 60 move 1270 60 \
    -- move 10 60 mark left hold move 640 360 mark centre hold release 272
  await_desktop 2 "held at the right edge (animations $animated)"
  await_desktop 3 "held on at the right edge (animations $animated)"
  "$ANDROMEDA" settle > /dev/null
  glow=$(edge_glow)
  ((glow <= 20)) || { pointer_release; echo "the right edge still glows at the last desktop: $glow accent pixels"; exit 1; }
  expect_on 1 "holding at the edge (animations $animated)"
  pointer_step left
  await_desktop 2 "held at the left edge (animations $animated)"
  # Away from the edge the row comes to rest, on whichever desktop it has reached, and the drop lands there.
  pointer_step centre
  "$ANDROMEDA" settle > /dev/null
  pointer_release
  "$ANDROMEDA" settle > /dev/null
  [[ $(workspace_of edge-b) == "HEADLESS-1:$(active)" ]] \
    || { echo "the drop on desktop $(active) left the window on $(workspace_of edge-b) (animations $animated)"; exit 1; }

  # Back beside edge-a for the next round.
  "$ANDROMEDA" msg overview-close > /dev/null
  "$ANDROMEDA" settle > /dev/null
  "$ANDROMEDA" msg window-move-to-workspace:1 > /dev/null
  "$ANDROMEDA" settle > /dev/null
  expect_on 1 "moving it back"
done
echo "a held window glides the Deck to its ends and lands where it is dropped"
