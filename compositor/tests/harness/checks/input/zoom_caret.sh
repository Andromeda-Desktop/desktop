#!/usr/bin/env bash
# input.accessibility.zoom: the magnified view brings in the text cursor of a window that has text input, with no
# input method running, and the pointer takes it back when it moves.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly OBSERVER="${ANDROMEDA_SEAT_LOG_CLIENT:-./build-debug/tests/seat-log-client}"
readonly LOG="$ANDROMEDA_RUNTIME_DIR/zoom-caret.log"

cat >> "$ANDROMEDA_CONFIG" <<'CONF'

[animation]
enabled = false
CONF
"$ANDROMEDA" msg config-reload > /dev/null
trap 'rm -f "$(dirname "$ANDROMEDA_CONFIG")/settings.toml"' EXIT
"$ANDROMEDA_POINTER_CLIENT" 1280 720 move 40 40 > /dev/null
"$ANDROMEDA" msg zoom-toggle > /dev/null
"$ANDROMEDA" msg zoom-in > /dev/null
"$ANDROMEDA" msg zoom-in > /dev/null

ENABLE_TEXT_INPUT=1 TEXT_INPUT_CURSOR_RECT=500,300,2,20 "$OBSERVER" zoom-caret > "$LOG" 2>&1 &
await_active zoom-caret
await_lines "$LOG" text-input-enter 1
"$ANDROMEDA" settle > /dev/null

# shows X Y W H: the magnified view holds that rectangle of the layout.
shows() {
  "$ANDROMEDA" zoom --json | jq -e --argjson x "$1" --argjson y "$2" --argjson w "$3" --argjson h "$4" \
    '.[0] | .factor > 2.9 and .view.x <= $x and .view.y <= $y and .view.x + .view.width >= $x + $w
      and .view.y + .view.height >= $y + $h' > /dev/null
}
read -r x y < <("$ANDROMEDA" windows --json | jq -r '.[] | select(.title == "zoom-caret") | "\(.x) \(.y)"')
if ! shows $((x + 500)) $((y + 300)) 2 20; then
  echo "the view did not bring the text cursor in (window at $x,$y): $("$ANDROMEDA" zoom --json)"
  exit 1
fi
"$ANDROMEDA_POINTER_CLIENT" 1280 720 move 60 60 > /dev/null
"$ANDROMEDA" settle > /dev/null
if ! shows 60 60 1 1 || shows $((x + 500)) $((y + 300)) 2 20; then
  echo "the pointer did not take the view back: $("$ANDROMEDA" zoom --json)"
  exit 1
fi
echo "the view follows the text cursor and hands back to the pointer"
