#!/usr/bin/env bash
# An app that asks for maximize or unmaximize while its window is fullscreen: nothing changes on screen, and leaving
# fullscreen shows the state it asked for. The first size of a floating window survives all of it.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

printf '[layout]\nmode = "scrolling"\n[layout.scrolling]\ndefault_extent_fraction = 0.5\n[animation]\nenabled = false\n' \
  >> "$ANDROMEDA_CONFIG"
"$ANDROMEDA" msg config-reload > /dev/null
# A panel, so that the edges a window can maximize to are not the edges of the screen.
"$ANDROMEDA_LAYER_CLIENT" HEADLESS-1 40 > "$ANDROMEDA_RUNTIME_DIR/panel.log" 2>&1 &
await_events "$ANDROMEDA_RUNTIME_DIR/panel.log" ready 1 "the panel"

readonly LOG="$ANDROMEDA_RUNTIME_DIR/window.log"
mkfifo "$ANDROMEDA_RUNTIME_DIR/window.control"
exec {control}<> "$ANDROMEDA_RUNTIME_DIR/window.control"
MAXIMIZE_ON_STDIN=1 FULLSCREEN_ON_STDIN=1 RESIZE_FILL_COLOR=0xFF5577AA LOG_CONFIGURES=1 \
  "$ANDROMEDA_UNMAP_CLIENT" window 640 360 <&"$control" > "$LOG" 2>&1 &
await_window window

box() { "$ANDROMEDA" windows --json | jq -r '.[0] | "\(.x) \(.y) \(.w) \(.h)"'; }
box_is() { [[ $(box) == "$1" ]]; }
# send <byte> <answer>: the client makes one request and prints a line for it.
send() {
  local seen
  seen=$(events "$LOG" "$2")
  printf '%s' "$1" >&"$control"
  await_lines "$LOG" "$2" $((seen + 1))
  "$ANDROMEDA" settle
}
expect() {
  await_until 100 0.05 box_is "$2" || { echo "$1: $(box), want $2"; exit 1; }
}

"$ANDROMEDA" msg window-toggle-floating > /dev/null
"$ANDROMEDA" settle
send s surface-committed
readonly SMALL=$(box)
send m maximize-requested
readonly MAXIMIZED=$(box)
[[ $MAXIMIZED != "$SMALL" ]] || { echo "the client's maximize did nothing: $SMALL"; exit 1; }
send M unmaximize-requested
expect "unmaximize before fullscreen" "$SMALL"
readonly SCREEN="0 0 1280 720"

send f fullscreen-requested
expect "fullscreen" "$SCREEN"
send m maximize-requested
expect "maximize under fullscreen" "$SCREEN"
send u unfullscreen-requested
expect "leaving fullscreen after a maximize" "$MAXIMIZED"
send f fullscreen-requested
expect "fullscreen again" "$SCREEN"
send M unmaximize-requested
expect "unmaximize under fullscreen" "$SCREEN"
send u unfullscreen-requested
expect "leaving fullscreen after an unmaximize" "$SMALL"
send f fullscreen-requested
send m maximize-requested
send u unfullscreen-requested
send M unmaximize-requested
expect "unmaximize after leaving fullscreen" "$SMALL"

# In a split layout maximize means the edges of the screen, and it must not take the window out of fullscreen.
"$ANDROMEDA" msg window-toggle-floating > /dev/null
"$ANDROMEDA" msg workspace-set-layout:dwindle > /dev/null
"$ANDROMEDA_UNMAP_CLIENT" neighbour 400 300 > "$ANDROMEDA_RUNTIME_DIR/neighbour.log" 2>&1 &
await_window neighbour
"$ANDROMEDA" settle
box() { "$ANDROMEDA" windows --json | jq -r '.[] | select(.title == "window") | "\(.x) \(.y) \(.w) \(.h)"'; }
"$ANDROMEDA" msg "window-focus:$("$ANDROMEDA" windows --json | jq -r '.[] | select(.title == "window") | .id')" > /dev/null
readonly TILE=$(box)
send f fullscreen-requested
expect "a fullscreen tile" "$SCREEN"
send m maximize-requested
expect "maximize under a fullscreen tile" "$SCREEN"
send M unmaximize-requested
expect "unmaximize under a fullscreen tile" "$SCREEN"
send u unfullscreen-requested
expect "the tile after fullscreen" "$TILE"
send f fullscreen-requested
send m maximize-requested
send u unfullscreen-requested
[[ $(box) != "$TILE" && $(box) != "$SCREEN" ]] || await_until 100 0.05 eval '! box_is "$TILE" && ! box_is "$SCREEN"' \
  || { echo "the tile did not maximize to the edges after fullscreen: $(box)"; exit 1; }
send M unmaximize-requested
expect "the tile after its unmaximize" "$TILE"
echo "maximize requests under fullscreen decide only where the window returns to"
