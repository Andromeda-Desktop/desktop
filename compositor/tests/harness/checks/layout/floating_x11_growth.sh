#!/usr/bin/env bash
# harness: xwayland=true
# A floating X11 window that was inside the screen stays inside when it asks to grow without naming a position.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly TITLE=x11-growth
readonly LOG="$ANDROMEDA_RUNTIME_DIR/$TITLE.log"
readonly CONTROL="$ANDROMEDA_RUNTIME_DIR/$TITLE.fifo"

cat >> "$ANDROMEDA_CONFIG" <<'EOF'

[[window_rule]]
match.title = "^x11-growth$"
default_floating = true
default_floating_size_px = { width = 600, height = 400 }
default_position = { x = 20, y = 20, anchor = "bottom_right" }
EOF
"$ANDROMEDA" msg config-reload > /dev/null

mkfifo "$CONTROL"
exec {control_fd}<> "$CONTROL"
"$ANDROMEDA_XWAYLAND_SHAPE_CLIENT" "$TITLE" managed unshaped < "$CONTROL" > "$LOG" 2>&1 &
await_lines "$LOG" 'done mapped ' 1
await_window "$TITLE"
"$ANDROMEDA" settle > /dev/null

box() {
  window_by_title "$TITLE" | jq -r '"\(.x) \(.y) \(.w) \(.h)"'
}

read -r x y w h < <(box)
read -r output_w output_h < <("$ANDROMEDA" outputs --json | jq -r '.[0].usable_area | "\(.x + .width) \(.y + .height)"')
if ((w != 600 || h != 400 || x + w > output_w || y + h > output_h || x + 800 <= output_w)); then
  echo "setup: expected a 600x400 window near the bottom right of ${output_w}x$output_h, got ${w}x$h at $x,$y"
  exit 1
fi

printf 'resize\n' >&"$control_fd"
await_lines "$LOG" 'resized 800x500' 1
"$ANDROMEDA" settle > /dev/null

read -r x y w h < <(box)
if ((w != 800 || h != 500 || x + w > output_w || y + h > output_h)); then
  echo "the grown window left the ${output_w}x$output_h area: ${w}x$h at $x,$y"
  exit 1
fi
