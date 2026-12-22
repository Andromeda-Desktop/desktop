#!/usr/bin/env bash
# A window restored while it still minimizes goes on from the picture on screen, on the frozen clock: the restore
# changes neither its box nor its opacity, no second copy keeps shrinking behind it, and it lands on its own box.
set -euo pipefail

source "$ANDROMEDA_HARNESS_LIB"

readonly IMAGE="$ANDROMEDA_RUNTIME_DIR/minimize-restore-carry.png"

cat >> "$ANDROMEDA_CONFIG" <<'EOF'

[layout]
mode = "floating"

[colors]
backdrop = "#000000FF"

[appearance]
# The window highlight lightens the edge pixels this check measures.
window_edge = false
border_width = 0
outer_border_width = 0
corner_radius = 0

[appearance.shadow]
enabled = false

[animation.windows_out]
duration_ms = 1000
curve = "linear"
scale = 0.5
EOF
"$ANDROMEDA" msg config-reload > /dev/null

FILL_COLOR=0xFFFF0000 "$ANDROMEDA_UNMAP_CLIENT" minimize-carry 400 300 \
  > "$ANDROMEDA_RUNTIME_DIR/minimize-carry.log" 2>&1 &
await_count 1
"$ANDROMEDA" settle > /dev/null
read -r x y w h id < <("$ANDROMEDA" windows --json | jq -r '.[0] | "\(.x) \(.y) \(.w) \(.h) \(.id)"')

# "x y w h red" of the window on screen, its red at the centre.
picture() {
  local box red
  grim "$IMAGE"
  box=$("$ANDROMEDA_PIXEL_PROBE" "$IMAGE" bbox 'r > 0.1 && g < 0.1 && b < 0.1')
  read -r red _ < <("$ANDROMEDA_PIXEL_PROBE" "$IMAGE" pixel $((x + w / 2)) $((y + h / 2)))
  echo "$box $red"
}
near() { local d=$(($1 - $2)); ((d <= $3 && d >= -$3)); }

"$ANDROMEDA" clock-freeze > /dev/null
"$ANDROMEDA" msg window-minimize > /dev/null
await_field minimize-carry minimized true
"$ANDROMEDA" clock-advance 1 > /dev/null
"$ANDROMEDA" clock-advance 400 > /dev/null
read -r ax ay aw ah ared < <(picture)
if ((aw >= w - 20 || aw <= w / 2 || ared < 60 || ared > 220)); then
  echo "400 ms into the minimize: want a smaller, partly faded window, got ${aw}x${ah} at red $ared"
  exit 1
fi

"$ANDROMEDA" msg "window-focus:$id" > /dev/null
await_field minimize-carry minimized false
read -r bx by bw bh bred < <(picture)
if ! { near "$ax" "$bx" 2 && near "$ay" "$by" 2 && near "$aw" "$bw" 3 && near "$ah" "$bh" 3 && near "$ared" "$bred" 8; }; then
  echo "the restore jumped: ${aw}x${ah}+${ax}+${ay} red $ared -> ${bw}x${bh}+${bx}+${by} red $bred"
  exit 1
fi

"$ANDROMEDA" clock-advance 3000 > /dev/null
"$ANDROMEDA" settle > /dev/null
read -r bx by bw bh bred < <(picture)
if ! { near "$x" "$bx" 1 && near "$y" "$by" 1 && near "$w" "$bw" 1 && near "$h" "$bh" 1 && ((bred > 250)); }; then
  echo "the restored window rests at ${bw}x${bh}+${bx}+${by} red $bred, want ${w}x${h}+${x}+${y}"
  exit 1
fi
"$ANDROMEDA" clock-resume > /dev/null
echo "a restore takes over the minimizing window at ${aw}x${ah}, red $ared"
