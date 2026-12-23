#!/usr/bin/env bash
# A tile drag that ends without a drop, here because another window closes, puts the tile back where it was.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

printf '[layout.scrolling]\ndefault_extent_fraction = 0.333\n[animation]\nenabled = false\n' >> "$ANDROMEDA_CONFIG"
"$ANDROMEDA" msg config-reload > /dev/null
for title in left middle right; do
  "$ANDROMEDA_UNMAP_CLIENT" "$title" 400 300 > "$ANDROMEDA_RUNTIME_DIR/$title.log" 2>&1 &
  await_events "$ANDROMEDA_RUNTIME_DIR/$title.log" mapped 1
done
"$ANDROMEDA" settle
order() { "$ANDROMEDA" windows --json | jq -r 'sort_by(.column) | map("\(.title):\(.column)") | join(" ")'; }
[[ $(order) == "left:0 middle:1 right:2" ]] || { echo "setup: $(order)"; exit 1; }

read -r x y right < <("$ANDROMEDA" windows --json | jq -r \
  '(.[] | select(.title == "left") | "\(.x + .w / 2 | round) \(.y + .h / 2 | round)") + " " + (.[] | select(.title == "right") | .id)')
pointer_hold 1280 720 move "$x" "$y" mod logo press 272 move $((x + 60)) $((y + 40)) move $((x + 120)) $((y + 80)) \
  -- release 272 mod none
[[ $(order) == left:-1* ]] || { echo "the drag did not lift the tile: $(order)"; exit 1; }
"$ANDROMEDA" msg "window-kill:$right" > /dev/null
for _ in $(seq 60); do
  [[ $("$ANDROMEDA" windows --json | jq length) == 2 ]] && break
  sleep 0.05
done
pointer_release
"$ANDROMEDA" settle
if [[ $(order) != "left:0 middle:1" ]]; then
  echo "the dragged tile did not return to its column: $(order)"
  exit 1
fi
