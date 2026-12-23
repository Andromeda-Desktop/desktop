#!/usr/bin/env bash
# A floating window that opened fullscreen gets a window-sized box when it leaves fullscreen.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

cat >> "$ANDROMEDA_CONFIG" <<'CONFIG'
[animation]
enabled = false
[[window_rule]]
match.title = "^plain$"
default_floating = true
default_fullscreen = true
[[window_rule]]
match.title = "^sized$"
default_floating = true
default_fullscreen = true
default_floating_size_px = { width = 500, height = 320 }
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null
for title in plain sized; do
  FOLLOW_CONFIGURES=1 "$ANDROMEDA_UNMAP_CLIENT" "$title" 400 300 > "$ANDROMEDA_RUNTIME_DIR/$title.log" 2>&1 &
  await_events "$ANDROMEDA_RUNTIME_DIR/$title.log" mapped 1
  "$ANDROMEDA" msg window-toggle-fullscreen > /dev/null
  "$ANDROMEDA" settle
  box=$("$ANDROMEDA" windows --json | jq -r --arg t "$title" '.[] | select(.title == $t) | "\(.w) \(.h) \(.x) \(.y)"')
  read -r w h x y <<< "$box"
  if ((w > 1000 || h > 600 || x <= 0 || y <= 0)); then
    echo "$title still covers the output after leaving fullscreen: $box"
    exit 1
  fi
done
[[ "$w $h" == "500 320" ]] || { echo "the rule's size was not used: $w $h"; exit 1; }
