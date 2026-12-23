#!/usr/bin/env bash
# A desktop that scrolls into the Deck's view on a spare slot is drawn: its card shows the desktop's window, both
# scrolling right to the last desktop and back to the first.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

cat >> "$ANDROMEDA_CONFIG" <<'EOF'

[layout]
mode = "floating"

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

readonly COLORS=(0xFFE04040 0xFF40E040 0xFF4040E0 0xFFE0E040 0xFF40E0E0 0xFFE040E0)
readonly PREDICATES=(
  'r > 0.7 && g < 0.4 && b < 0.4'
  'r < 0.4 && g > 0.7 && b < 0.4'
  'r < 0.4 && g < 0.4 && b > 0.7'
  'r > 0.7 && g > 0.7 && b < 0.4'
  'r < 0.4 && g > 0.7 && b > 0.7'
  'r > 0.7 && g < 0.4 && b > 0.7'
)
for index in 0 1 2 3 4 5; do
  "$ANDROMEDA" msg "workspace-switch:$((index + 1))" > /dev/null
  FILL_COLOR=${COLORS[index]} "$ANDROMEDA_UNMAP_CLIENT" "deck-$index" 700 450 > /dev/null 2>&1 &
  await_count $((index + 1))
done
"$ANDROMEDA" msg workspace-switch:1 > /dev/null
"$ANDROMEDA" settle > /dev/null
"$ANDROMEDA" msg overview-open > /dev/null
"$ANDROMEDA" settle > /dev/null

# The window's card on the centre desktop: it fills 266x171 around the middle of a 1280x720 output.
readonly CENTRE='200x100+540+310'
readonly SHOT="$ANDROMEDA_RUNTIME_DIR/deck-spare.png"
expect_centre() {
  local index=$1
  grim -o HEADLESS-1 "$SHOT"
  local count
  count=$("$ANDROMEDA_PIXEL_PROBE" "$SHOT" count "${PREDICATES[index]}" "$CENTRE")
  ((count >= 15000)) || { echo "desktop $((index + 1)) is not drawn in the Deck after scrolling to it: $count of 20000 pixels"; exit 1; }
}

expect_centre 0
for target in 3 5 0; do
  "$ANDROMEDA" msg "workspace-switch:$((target + 1))" > /dev/null
  "$ANDROMEDA" settle > /dev/null
  expect_centre "$target"
done
echo "every desktop reached on a spare slot is drawn"
