#!/usr/bin/env bash
# dsk_shell_v1 peek shows the peeked window over the desktop, even when a larger window with window glass sits above
# it. A window faded out by the peek drops below full opacity, which turns its glass on; that glass must fade with it,
# also after the window commits again (here a maximize), or its blurred backdrop covers the peeked window.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly SHELL_CLIENT="${ANDROMEDA_DESKTOP_CLIENT:-./build-debug/tests/desktop-client}"
readonly SHELL_LOG="$ANDROMEDA_RUNTIME_DIR/shell-events.log"
readonly SHELL_FIFO="$ANDROMEDA_RUNTIME_DIR/shell-control"
readonly IMAGE="$ANDROMEDA_RUNTIME_DIR/peek_glass.png"
readonly BLUE='b > 0.8 && r < 0.2 && g < 0.2'
readonly RED='r > 0.8 && g < 0.2 && b < 0.2'

cat >> "$ANDROMEDA_CONFIG" <<'EOF'

[layout]
mode = "floating"

[animation]
enabled = false

[appearance.blur]
enabled = true

[[window_rule]]
match.title = "^peek-top$"
blur = true
EOF
"$ANDROMEDA" msg config-reload > /dev/null

FILL_COLOR=0xFF0000FF "$ANDROMEDA_UNMAP_CLIENT" peek-under 400 300 > /dev/null 2>&1 &
await_count 1
# The focused window above is larger than the peeked one and covers it, as a big terminal over a browser does.
FILL_COLOR=0xFFFF0000 FOLLOW_CONFIGURES=1 "$ANDROMEDA_UNMAP_CLIENT" peek-top 900 600 > /dev/null 2>&1 &
await_count 2
"$ANDROMEDA" settle

read -r ux uy uw uh < <(window_by_title peek-under | jq -r '"\(.x) \(.y) \(.w) \(.h)"')
probe="40x40+$((ux + uw / 2 - 20))+$((uy + uh / 2 - 20))"
grim -o HEADLESS-1 "$IMAGE"
if (($("$ANDROMEDA_PIXEL_PROBE" "$IMAGE" count "$RED" "$probe") < 1500)); then
  echo "setup: the larger window does not cover the middle of the smaller one"
  exit 1
fi

mkfifo "$SHELL_FIFO"
exec {shell_fd}<> "$SHELL_FIFO"
DESKTOP_CLIENT_SHELL_VERSION=13 "$SHELL_CLIENT" shell-events <&"$shell_fd" > "$SHELL_LOG" 2>&1 &
await_events "$SHELL_LOG" ready 1 "the shell stand-in"

under_id=$(window_by_title peek-under | jq -r '.id')
echo "peek $under_id" >&"$shell_fd"
echo 'mark peeked' >&"$shell_fd"
await_events "$SHELL_LOG" "mark peeked" 1 "the peek"
"$ANDROMEDA" settle
grim -o HEADLESS-1 "$IMAGE"
shown=$("$ANDROMEDA_PIXEL_PROBE" "$IMAGE" count "$BLUE" "$probe")
if ((shown < 1500)); then
  echo "the peeked window is not readable under the faded window ($shown of 1600 blue pixels)"
  exit 1
fi

# The faded window commits again at a new size, which rebuilds its glass.
"$ANDROMEDA" msg window-toggle-maximize > /dev/null
"$ANDROMEDA" settle
grim -o HEADLESS-1 "$IMAGE"
shown=$("$ANDROMEDA_PIXEL_PROBE" "$IMAGE" count "$BLUE" "$probe")
if ((shown < 1500)); then
  echo "after the faded window committed again, its glass covers the peeked window ($shown of 1600 blue pixels)"
  exit 1
fi

echo 'end-peek' >&"$shell_fd"
echo 'mark ended' >&"$shell_fd"
await_events "$SHELL_LOG" "mark ended" 1 "the end of the peek"
"$ANDROMEDA" settle
grim -o HEADLESS-1 "$IMAGE"
back=$("$ANDROMEDA_PIXEL_PROBE" "$IMAGE" count "$RED" "$probe")
if ((back < 1500)); then
  echo "the window above did not come back when the peek ended ($back of 1600 red pixels)"
  exit 1
fi
echo "the peeked window stays readable under a larger glass window, and the window comes back after the peek"
