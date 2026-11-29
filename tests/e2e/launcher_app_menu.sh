#!/usr/bin/env bash
# Launcher app-menu search end to end: a GTK 4 window exports a menubar (org.gtk.Menus); the launcher opened over it
# finds "Get Info" from the File menu, and Enter runs that menu action in the app. Artifacts in $OUT
# (default ./artifacts/launcher-app-menu).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/launcher-app-menu}
E2E_DIR=$(cd "$(dirname "$0")" && pwd)
export E2E_DIR
source "$E2E_DIR/lib.sh"
boot_headless 1

export ANDROMEDA_LOG_LEVEL=debug
with_noctalia '
  wtype -s 3600000 &
  GDK_BACKEND=wayland python3 -I "$E2E_DIR/menu_app.py" Notes > "$OUT/menu-app.log" 2>&1 &
  notes_focused() { [[ $("$ANDROMEDA" windows --json | jq -r ".[] | select(.focused) | .title") == Notes ]]; }
  wait_for "the menu window did not take focus" notes_focused

  answered() { grep -q "launcher-menu.*[1-9][0-9]* menu commands for \"get info\"" "$OUT/noctalia.log"; }
  # The menu loads async on open: the first query may come before it and get no rows; the load asks again.
  "$NOCTALIA" msg panel-open launcher "get info" > /dev/null
  wait_for "the launcher found no menu command" answered
  "$NOCTALIA" msg status > /dev/null; "$ANDROMEDA" settle > /dev/null
  grim "$OUT/launcher.png"

  wtype -k Return
  wait_for "Enter did not run the menu action" eval "grep -q \"activated get-info\" \"$OUT/menu-app.log\""
'
echo "PASS; artifacts: $OUT"
