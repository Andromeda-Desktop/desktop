#!/usr/bin/env bash
# Terminal link menu Quick Look: the shell prints a file:// hyperlink (OSC 8, as ls --hyperlink writes) over the whole
# grid; a right click on it opens the link menu, and its Quick Look item sends ShowFile for that file to the previewer
# (a windowless mock on a private bus). Fails when the window does not map, the menu has no Quick Look item (the third
# key lands elsewhere), or no ShowFile reaches the previewer within 10 s. Artifacts in $OUT
# (default ./artifacts/terminal-link-quick-look).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/terminal-link-quick-look}
source "$(dirname "$0")/lib.sh"
TERMINAL_APP=${TERMINAL_APP:-$ROOT/apps/terminal/build/andromeda-terminal}
POINTER=$ROOT/compositor/build-debug/tests/pointer-client
HOME_DIR=$RUNTIME/home
mkdir -p "$OUT" "$HOME_DIR"
fail() { echo "FAIL: $*"; shot fail; exit 1; }
boot_headless 1

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
DBUS_SESSION_BUS_ADDRESS="$BUS" python3 -I "$ROOT/tests/e2e/mock_previewer.py" "$OUT/previewer.log" > "$OUT/previewer.out" 2>&1 &
wait_for "the previewer mock did not start" grep -q ready "$OUT/previewer.out"

# Every row is the link, so a click in the middle of the window lands on it whatever the padding and font.
note=$RUNTIME/note.txt
echo hello > "$note"
cat > "$RUNTIME/test-shell" <<SH
#!/bin/sh
i=0
while [ \$i -lt 80 ]; do
  printf '\033]8;;file://%s\033\\\\note-link-note-link-note-link-note-link-note-link-note-link-note-link-note-link\033]8;;\033\\\\\n' "$note"
  i=\$((i + 1))
done
echo ready > "$RUNTIME/printed"
exec sleep 600
SH
chmod +x "$RUNTIME/test-shell"

run env DBUS_SESSION_BUS_ADDRESS="$BUS" HOME="$HOME_DIR" XDG_DATA_HOME="$HOME_DIR/.local/share" \
  XDG_STATE_HOME="$HOME_DIR/.local/state" XDG_CONFIG_HOME="$HOME_DIR/.config" XDG_CACHE_HOME="$HOME_DIR/.cache" \
  SHELL="$RUNTIME/test-shell" ANDROMEDA_LOG_LEVEL=debug "$TERMINAL_APP" > "$OUT/terminal.log" 2>&1 &
geometry() { run "$ANDROMEDA" windows --json | jq -r '[.. | objects | select(.app_id? // "" | test("Terminal"))][0] // empty | "\(.x) \(.y) \(.w) \(.h)"'; }
mapped() { read -r _ _ w _ <<< "$(geometry)"; [[ -n ${w:-} && $w -gt 0 ]]; }
wait_for "no Terminal window" mapped
wait_for "the shell printed no links" test -s "$RUNTIME/printed"
run "$ANDROMEDA" settle > /dev/null
read -r x y w h <<< "$(geometry)"

# The pointer leaves the menu after the right click, so no row is under it: Down goes to Open Link, then Quick Look.
run "$POINTER" 1280 720 move $((x + w / 2)) $((y + h / 2)) click 273 > /dev/null
run "$ANDROMEDA" settle > /dev/null
shot menu
run "$POINTER" 1280 720 move 2 2 > /dev/null
run "$POINTER" 1280 720 keyboard-only tap 108 tap 108 tap 28 > /dev/null
wait_for "Quick Look did not reach the previewer" grep -q "ShowFile file://$note" "$OUT/previewer.log"
echo "PASS; artifacts: $OUT"
