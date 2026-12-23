#!/usr/bin/env bash
# Scrolling layout: a tile dropped at the right screen edge lands right after the window on show there, not at the far
# end of the row.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

cat >> "$ANDROMEDA_CONFIG" <<'CONFIG'
[animation]
enabled = false
[input.focus]
follows_mouse = false
[layout]
mode = "scrolling"
[layout.scrolling]
default_extent_fraction = 0.5
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null
for title in one two three four five; do
  FOLLOW_CONFIGURES=1 "$ANDROMEDA_UNMAP_CLIENT" "$title" 400 300 > "$ANDROMEDA_RUNTIME_DIR/$title.log" 2>&1 &
  await_events "$ANDROMEDA_RUNTIME_DIR/$title.log" mapped 1
done
"$ANDROMEDA" msg column-focus-first > /dev/null
"$ANDROMEDA" settle

# Columns one and two are on show; one is lifted, which leaves two and three there.
"$ANDROMEDA_POINTER_CLIENT" 1280 720 move 300 300 mod logo press 272 move 320 300 move 340 300 move 1278 360 \
  release 272 mod none
"$ANDROMEDA" settle
order=$("$ANDROMEDA" windows --json | jq -r 'sort_by(.x) | map(.title) | join(" ")')
if [[ $order != "two three one four five" ]]; then
  echo "dropped at the right edge, the row reads: $order"
  exit 1
fi
