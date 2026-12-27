#!/usr/bin/env bash
# A card held over the row above while that row's last window closes: the row goes away under the pointer. The release
# must not drop into it; the window stays in the desktop it is in and the overview goes on.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly BTN_LEFT=272
cat >> "$ANDROMEDA_CONFIG" <<'EOF'

[animation]
enabled = false

[layout]
mode = "scrolling"

[output.HEADLESS-1]
workspace_axis = "vertical"

[overview]
style = "strip"
zoom = 0.4
EOF
"$ANDROMEDA" msg config-reload > /dev/null

field() { "$ANDROMEDA" windows --json | jq -r --arg t "$1" --arg f "$2" '.[] | select(.title == $t) | .[$f]'; }

"$ANDROMEDA_UNMAP_CLIENT" above 400 300 > "$ANDROMEDA_RUNTIME_DIR/above.log" 2>&1 &
await_window above
"$ANDROMEDA" msg workspace-switch:2 > /dev/null
for title in dragged stays; do
  "$ANDROMEDA_UNMAP_CLIENT" "$title" 400 300 > "$ANDROMEDA_RUNTIME_DIR/$title.log" 2>&1 &
  await_window "$title"
done
"$ANDROMEDA" msg "window-focus:$(field dragged id)" > /dev/null
"$ANDROMEDA" settle

# The strip shows the active desktop at 0.4 of its size in the middle of the 1280x720 output.
read -r x y < <("$ANDROMEDA" windows --json | jq -r \
  '.[] | select(.title == "dragged") | "\(384 + (.x + .w / 2) * 0.4 | floor) \(216 + (.y + .h / 2) * 0.4 | floor)"')
"$ANDROMEDA" msg overview-open > /dev/null
"$ANDROMEDA" settle
pointer_hold 1280 720 move "$x" "$y" press "$BTN_LEFT" move $((x + 20)) $((y - 20)) move 640 150 move 640 100 \
  -- release "$BTN_LEFT"
"$ANDROMEDA" msg "window-kill:$(field above id)" > /dev/null
await_count 2
pointer_release
"$ANDROMEDA" settle
[[ $(field dragged workspace) == "$(field stays workspace)" ]] \
  || { echo "the card left its desktop: $(field dragged workspace), $(field stays workspace)"; exit 1; }
"$ANDROMEDA" msg overview-close > /dev/null
"$ANDROMEDA" settle
echo "a card held over a desktop that goes away drops nowhere"
