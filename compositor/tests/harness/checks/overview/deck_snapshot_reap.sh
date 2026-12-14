#!/usr/bin/env bash
# A window closing inside a baked Deck card leaves a fading snapshot in that card's slot. The card scrolling out of the
# view in the animation tick that also finishes the snapshot frees the slot while the animation pass still walks the
# snapshot: the pass must finish and the compositor keep serving (run it under `just mode=asan` for the memory check).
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
enabled = true

[animation.windows_out]
enabled = true
duration_ms = 4000
EOF
"$ANDROMEDA" msg config-reload > /dev/null
"$ANDROMEDA" settle > /dev/null

"$ANDROMEDA" msg workspace-switch:2 > /dev/null
FILL_COLOR=0xFFE04040 "$ANDROMEDA_UNMAP_CLIENT" deck-a 600 400 > /dev/null 2>&1 &
await_count 1
FILL_COLOR=0xFF4040E0 "$ANDROMEDA_UNMAP_CLIENT" deck-c 400 300 > /dev/null 2>&1 &
closing_pid=$!
await_count 2
"$ANDROMEDA" msg workspace-switch:3 > /dev/null
FILL_COLOR=0xFF40E040 "$ANDROMEDA_UNMAP_CLIENT" deck-b 600 400 > /dev/null 2>&1 &
await_count 3
"$ANDROMEDA" settle > /dev/null
"$ANDROMEDA" msg overview-open > /dev/null
"$ANDROMEDA" settle > /dev/null

readonly SHOT="$ANDROMEDA_RUNTIME_DIR/deck-reap.png"
"$ANDROMEDA" clock-freeze > /dev/null
grim -o HEADLESS-1 "$SHOT"
kill "$closing_pid"
await_count 2
grim -o HEADLESS-1 "$SHOT"
"$ANDROMEDA" msg workspace-switch:4 > /dev/null
grim -o HEADLESS-1 "$SHOT"
# One step that ends the scroll, moves desktop 2's card out of the view and finishes its closing window's fade.
"$ANDROMEDA" clock-advance 6000 > /dev/null
"$ANDROMEDA" clock-resume > /dev/null
"$ANDROMEDA" settle > /dev/null

[[ $("$ANDROMEDA" windows --json | jq length) -eq 2 ]] || { echo "the windows changed during the scroll"; exit 1; }
"$ANDROMEDA" msg overview-close > /dev/null
"$ANDROMEDA" settle > /dev/null
echo "a closing card scrolled out in the tick that ended its snapshot"
