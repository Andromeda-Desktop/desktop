#!/usr/bin/env bash
# harness: outputs=1
# A floating window that was inside the screen stays inside when its client grows it on its own, and no configure
# answers the growth.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly TITLE=floating-client-growth
readonly LOG="$ANDROMEDA_RUNTIME_DIR/$TITLE.log"
readonly CONTROL="$ANDROMEDA_RUNTIME_DIR/$TITLE.fifo"

cat >> "$ANDROMEDA_CONFIG" <<'EOF'

[[window_rule]]
match.title = "^floating-client-growth$"
default_floating = true
default_floating_size_px = { width = 300, height = 200 }
default_position = { x = 20, y = 20, anchor = "bottom_right" }
EOF
"$ANDROMEDA" msg config-reload > /dev/null

mkfifo "$CONTROL"
exec {control_fd}<> "$CONTROL"
WAYLAND_DEBUG=client CHILD_ON_STDIN=1 "$ANDROMEDA_SUBSURFACE_CLIENT" "$TITLE" 300 200 < "$CONTROL" > "$LOG" 2>&1 &
await_lines "$LOG" mapped 1
"$ANDROMEDA" settle > /dev/null

box() {
  window_by_title "$TITLE" | jq -r '"\(.x) \(.y) \(.w) \(.h)"'
}

read -r x y w h < <(box)
read -r output_w output_h < <("$ANDROMEDA" outputs --json | jq -r '.[0].usable_area | "\(.x + .width) \(.y + .height)"')
if ((w != 300 || h != 200 || x + w > output_w || y + h > output_h || x + w + 200 <= output_w)); then
  echo "setup: expected a 300x200 window near the bottom right of ${output_w}x$output_h, got ${w}x$h at $x,$y"
  exit 1
fi
readonly CONFIGURE='xdg_toplevel[@#][0-9]*\.configure('
configures=$(grep -c "$CONFIGURE" "$LOG")
((configures > 0)) || { echo "setup: the client log holds no configure"; exit 1; }

printf 'g' >&"$control_fd"
await_lines "$LOG" grew 1
"$ANDROMEDA" settle > /dev/null

read -r x y w h < <(box)
if ((w != 500 || h != 350 || x + w > output_w || y + h > output_h)); then
  echo "the grown window left the ${output_w}x$output_h area: ${w}x$h at $x,$y"
  exit 1
fi
if (($(grep -c "$CONFIGURE" "$LOG") != configures)); then
  echo "the growth was answered with a configure: $(grep "$CONFIGURE" "$LOG" | tr '\n' '|')"
  exit 1
fi
