#!/usr/bin/env bash
# A strip held by a layout-scroll-drag while its only window moves to another workspace: the emptied workspace goes away
# and the scroll with it. Motion and release after that touch no strip, and the next scroll drag works.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly BTN_MIDDLE=274
cat >> "$ANDROMEDA_CONFIG" <<'EOF'

[animation]
enabled = false

[layout]
mode = "scrolling"

[layout.scrolling]
default_extent_fraction = 0.8

[keybinds]
"Mod+MouseMiddle" = "layout-scroll-drag"
EOF
"$ANDROMEDA" msg config-reload > /dev/null

left() { "$ANDROMEDA" windows --json | jq -r --arg t "$1" '.[] | select(.title == $t) | .x'; }

# One strip, a workspace for each of the two endings, and one more: the last workspace stays when it empties.
workspace=1
for title in one two held-motion held-release last; do
  [[ $title == two ]] || "$ANDROMEDA" msg "workspace-switch:$((workspace++))" > /dev/null
  "$ANDROMEDA_UNMAP_CLIENT" "$title" 400 300 > "$ANDROMEDA_RUNTIME_DIR/$title.log" 2>&1 &
  await_window "$title"
done
workspaces() { "$ANDROMEDA" workspaces --json | jq length; }

for ending in motion release; do
  "$ANDROMEDA" msg workspace-switch:2 > /dev/null
  "$ANDROMEDA" settle
  steps=()
  [[ $ending == release ]] || steps=(move 500 360 move 400 360)
  [[ $("$ANDROMEDA" windows --json | jq -r '.[] | select(.active) | .title') == "held-$ending" ]] \
    || { echo "setup: $ending is not the active window"; exit 1; }
  pointer_hold 1280 720 move 700 360 mod logo press "$BTN_MIDDLE" move 660 360 move 600 360 \
    -- "${steps[@]}" release "$BTN_MIDDLE" mod none
  before=$(workspaces)
  "$ANDROMEDA" msg window-move-to-workspace:1 > /dev/null
  (($(workspaces) < before)) || { echo "the emptied workspace is still there"; exit 1; }
  before=$(left one)
  pointer_release
  "$ANDROMEDA" settle
  [[ $(left one) == "$before" ]] || { echo "$ending: the other strip moved: $before -> $(left one)"; exit 1; }
done

"$ANDROMEDA" msg column-focus-first > /dev/null
"$ANDROMEDA" settle
before=$(left one)
"$ANDROMEDA_POINTER_CLIENT" 1280 720 move 900 360 mod logo press "$BTN_MIDDLE" move 850 360 move 350 360 \
  release "$BTN_MIDDLE" mod none
"$ANDROMEDA" settle
(($(left one) < before)) || { echo "the next scroll drag did not pan: $before -> $(left one)"; exit 1; }
echo "a scroll whose workspace went away ends without touching another strip"
