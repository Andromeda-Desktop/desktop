#!/usr/bin/env bash
# A right-click on a title bar focuses the window and asks the shell for its menu at that point of the output; the
# application never sees the click, and a right-click on its content stays its own.
set -euo pipefail
source "$(dirname "$ANDROMEDA_HARNESS_LIB")/title_bar.sh"
readonly SHELL_CLIENT="${ANDROMEDA_DESKTOP_CLIENT:-./build-debug/tests/desktop-client}"
readonly SHELL_LOG="$ANDROMEDA_RUNTIME_DIR/shell-events.log"
readonly APP_LOG="$ANDROMEDA_RUNTIME_DIR/pointer-window.log"
readonly TITLE=ssd-float-menu
title_bar_config
"$SHELL_CLIENT" shell-events > "$SHELL_LOG" 2>&1 &
await_events "$SHELL_LOG" ready 1 "the shell stand-in"
env XDG_DECORATION=server LOG_POINTER=1 "$ANDROMEDA_FRACTIONAL_CLIENT" "$TITLE" 480 300 > "$APP_LOG" 2>&1 &
title_bar_wait_box "$TITLE" 480x300+173+109
"$ANDROMEDA" settle > /dev/null

"$ANDROMEDA_POINTER_CLIENT" 1280 720 move 300 95 click 273
await_lines "$SHELL_LOG" "action window-menu $(title_bar_window "$TITLE" | jq -r .id) HEADLESS-1 300 95" 1
title_bar_wait_field "$TITLE" active true
title_bar_wait_box "$TITLE" 480x300+173+109

"$ANDROMEDA_POINTER_CLIENT" 1280 720 move 300 200 click 273
await_lines "$APP_LOG" 'pointer-button 273 1' 1
if (($(grep -c 'window-menu' "$SHELL_LOG") != 1)); then
  echo "a click on the content asked for the window menu: $(cat "$SHELL_LOG")"
  exit 1
fi
if (($(grep -c '^pointer-button 273 1' "$APP_LOG") != 1)); then
  echo "the title bar click reached the application: $(cat "$APP_LOG")"
  exit 1
fi
echo "the title bar asks the shell for the window menu and keeps the click from the application"
