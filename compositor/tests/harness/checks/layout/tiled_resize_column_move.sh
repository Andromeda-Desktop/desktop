#!/usr/bin/env bash
# A pointer resize keeps resizing the window it grabbed when a binding moves that window's column mid-drag.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

printf '[layout.scrolling]\ndefault_extent_fraction = 0.333\n[animation]\nenabled = false\n[input.focus]\nfollows_mouse = false\n' >> "$ANDROMEDA_CONFIG"
"$ANDROMEDA" msg config-reload > /dev/null
for title in first grabbed last; do
  FOLLOW_CONFIGURES=1 "$ANDROMEDA_UNMAP_CLIENT" "$title" 400 300 > "$ANDROMEDA_RUNTIME_DIR/$title.log" 2>&1 &
  await_events "$ANDROMEDA_RUNTIME_DIR/$title.log" mapped 1
done
"$ANDROMEDA" msg window-focus-left > /dev/null
"$ANDROMEDA" settle
width() { "$ANDROMEDA" windows --json | jq -r --arg t "$1" '.[] | select(.title == $t) | .w | round'; }
read -r x y < <("$ANDROMEDA" windows --json | jq -r '.[] | select(.title == "grabbed") | "\(.x + .w - 28 | round) \(.y + .h / 2 | round)"')
before=$(width first)
pointer_hold 1280 720 move "$x" "$y" mod logo press 273 move $((x + 20)) "$y" move $((x + 60)) "$y" \
  -- move $((x + 70)) "$y" move $((x + 90)) "$y" release 273 mod none
for _ in $(seq 60); do
  held=$(width grabbed)
  ((held > before + 30)) && break
  sleep 0.05
done
"$ANDROMEDA" settle
held=$(width grabbed)
((held > before + 30)) || { echo "setup: the drag did not resize the window ($held)"; exit 1; }
"$ANDROMEDA" msg column-move-to-first > /dev/null
"$ANDROMEDA" settle
pointer_release
"$ANDROMEDA" settle
if (($(width first) != before || $(width grabbed) <= held)); then
  echo "after the move the drag resized the wrong column: first $before -> $(width first), grabbed $held -> $(width grabbed)"
  exit 1
fi
