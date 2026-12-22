#!/usr/bin/env bash
# Free mode: dragging a window's title bar to the top edge shows the Snap Layouts flyout, and dropping on a zone snaps
# the window there (DESIGN.md "Free mode Snap Layouts").
set -euo pipefail
source "$(dirname "$ANDROMEDA_HARNESS_LIB")/title_bar.sh"
cat >> "$ANDROMEDA_CONFIG" <<'CONFIG'
[input]
window_snapping = true
[animation]
enabled = false
[appearance]
border_width = 0
outer_border_width = 0
[appearance.title_bar]
mode = "forced"
[[window_rule]]
match.title = "^snap-flyout-drag$"
default_position = { x = 173, y = 274, anchor = "top_left" }
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null
"$ANDROMEDA" msg workspace-set-layout:floating > /dev/null
# A 40 px bar, as in a real session: the flyout opens under it, away from the edge that opened it.
"${ANDROMEDA_LAYER_CLIENT:-./build-debug/tests/layer-client}" HEADLESS-1 40 > "$ANDROMEDA_RUNTIME_DIR/bar.log" 2>&1 &
await_lines "$ANDROMEDA_RUNTIME_DIR/bar.log" ready 1
"$ANDROMEDA_FRACTIONAL_CLIENT" snap-flyout-drag 480 300 > "$ANDROMEDA_RUNTIME_DIR/client.log" 2>&1 &
title_bar_wait_box snap-flyout-drag 480x300+173+314
"$ANDROMEDA" settle > /dev/null
# The flyout opens at the top centre of the 1280 px output, 8 px under the bar: its third mini (thirds) sits at
# (680, 56) and its middle zone's centre at (712, 76). A drag follows the pointer once per frame, so the pointer rests
# at the edge, then on the bar between the edge and the flyout.
pointer_hold 1280 720 move 300 300 press 272 move 640 2 -- move 700 30 mark between hold move 712 76 release 272
"$ANDROMEDA" settle > /dev/null
pointer_step between
"$ANDROMEDA" settle > /dev/null
pointer_release
title_bar_wait_field snap-flyout-drag snap 3.2
echo "a title bar dragged to the top edge dropped on a Snap Layouts zone (3.2)"
