#!/usr/bin/env bash
# In dwindle and master, a window opened beside a maximized one returns it to its tile, so the two do not overlap.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

printf '[animation]\nenabled = false\n' >> "$ANDROMEDA_CONFIG"
for mode in dwindle master; do
  "$ANDROMEDA" msg "workspace-set-layout:$mode" > /dev/null
  FOLLOW_CONFIGURES=1 "$ANDROMEDA_UNMAP_CLIENT" "$mode-old" 400 300 > "$ANDROMEDA_RUNTIME_DIR/$mode-old.log" 2>&1 &
  old=$!
  await_events "$ANDROMEDA_RUNTIME_DIR/$mode-old.log" mapped 1
  "$ANDROMEDA" msg window-toggle-maximize-to-edges > /dev/null
  "$ANDROMEDA" settle
  FOLLOW_CONFIGURES=1 "$ANDROMEDA_UNMAP_CLIENT" "$mode-new" 400 300 > "$ANDROMEDA_RUNTIME_DIR/$mode-new.log" 2>&1 &
  new=$!
  await_events "$ANDROMEDA_RUNTIME_DIR/$mode-new.log" mapped 1
  "$ANDROMEDA" settle
  if ! "$ANDROMEDA" windows --json | jq -e 'sort_by(.x) | .[0].x + .[0].w <= .[1].x' > /dev/null; then
    echo "$mode: the windows overlap: $("$ANDROMEDA" windows --json | jq -c 'map([.title, .x, .y, .w, .h])')"
    exit 1
  fi
  kill "$old" "$new"
  for _ in $(seq 60); do
    [[ $("$ANDROMEDA" windows --json | jq length) == 0 ]] && break
    sleep 0.05
  done
done
