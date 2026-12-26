#!/usr/bin/env bash
# Terminal, links by letter (Ctrl+Shift+J): each link on screen gets a letter; typing it opens the link, with Shift it
# copies the link, and Escape or a key that is no letter of a link only takes the letters away.
# Fails when:
#   - the letters do not stand on the six links the shell printed,
#   - the link behind the words "the testing guide" does not say where it leads, or another one does,
#   - "S" does not open the second link, or Shift+D does not copy the path of the third,
#   - a letter reaches the shell while the letters show, or none does after them.
# Writes terminal.log, 1-letters.png, 2-after.png and, on a screen without links, 3-none.png to $OUT
# (default ./artifacts/terminal-links-by-letter).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/terminal-links-by-letter}
source "$(dirname "$0")/lib.sh"
TERMINAL_APP=${TERMINAL_APP:-$ROOT/apps/terminal/build/andromeda-terminal}
HOME_DIR=$RUNTIME/home
mkdir -p "$OUT" "$HOME_DIR/.local/share/applications" "$HOME_DIR/website/src" "$HOME_DIR/website/tests"
fail() { echo "FAIL: $*"; run grim "$OUT/fail.png" || true; exit 1; }
boot_headless 1

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT

# The browser of this test writes down what it is asked to open.
cat > "$RUNTIME/browser" <<SH
#!/bin/sh
echo "\$1" >> "$RUNTIME/opened"
SH
cat > "$HOME_DIR/.local/share/applications/test-browser.desktop" <<DESKTOP
[Desktop Entry]
Type=Application
Name=Test browser
Exec=$RUNTIME/browser %u
MimeType=x-scheme-handler/http;x-scheme-handler/https;
DESKTOP
mkdir -p "$HOME_DIR/.config"
printf '[Default Applications]\nx-scheme-handler/http=test-browser.desktop\nx-scheme-handler/https=test-browser.desktop\n' \
  > "$HOME_DIR/.config/mimeapps.list"
touch "$HOME_DIR/website/src/format.ts" "$HOME_DIR/website/tests/format.test.ts"

cat > "$RUNTIME/test-shell" <<SH
#!/bin/sh
cd "$HOME_DIR/website"
p() { printf '\033[36m~/website\033[0m on \033[35mmain\033[0m\r\n\033[32m\$\033[0m %s\r\n' "\$1"; }
p 'git push'
printf 'Pushed 3 changes to main.\r\nPreview  https://preview.example.com/website/214\r\n'
printf 'Checks   https://checks.example.com/runs/9081\r\n\r\n'
p 'npm test'
printf '\033[32m✓\033[0m basket adds up offers\r\n\033[31m✗\033[0m price shows two decimals\r\n'
printf '    at src/format.ts:12:8\r\n    at tests/format.test.ts:31:5\r\n\r\n'
printf 'Read more: \033]8;;https://docs.example.com/testing\033\\\\the testing guide\033]8;;\033\\\\\r\nLocal    http://localhost:5173\r\n\r\n'
echo ready > "$RUNTIME/printed"
while read -r line; do echo "\$line" >> "$RUNTIME/typed"; [ "\$line" = clear ] && printf '\033[2J\033[Hnothing here\r\n'; done
SH
chmod +x "$RUNTIME/browser" "$RUNTIME/test-shell"

run env DBUS_SESSION_BUS_ADDRESS="$BUS" HOME="$HOME_DIR" XDG_DATA_HOME="$HOME_DIR/.local/share" \
  XDG_STATE_HOME="$HOME_DIR/.local/state" XDG_CONFIG_HOME="$HOME_DIR/.config" XDG_CACHE_HOME="$HOME_DIR/.cache" \
  SHELL="$RUNTIME/test-shell" ANDROMEDA_LOG_LEVEL=debug "$TERMINAL_APP" > "$OUT/terminal.log" 2>&1 &
WAIT_S=10
mapped() { run "$ANDROMEDA" windows --json | jq -e '[.. | objects | select(.app_id? // "" | test("Terminal"))][0].w > 0' > /dev/null; }
wait_for "no Terminal window" mapped
wait_for "the shell printed no links" test -s "$RUNTIME/printed"
run "$ANDROMEDA" settle > /dev/null

letters() { run wtype -M ctrl -M shift -k j -m shift -m ctrl; }
shown() { [[ $(grep -c "link letters on $1 links" "$OUT/terminal.log") -ge $2 ]]; }
letters
wait_for "the letters did not stand on six links: $(grep "link letters" "$OUT/terminal.log" || true)" shown 6 1
grep -q "link letters on 6 links, 1 with their address" "$OUT/terminal.log" || fail "the marked link does not say where it leads"
sleep 0.5
run grim "$OUT/1-letters.png"
run wtype s
wait_for "S opened nothing" test -s "$RUNTIME/opened"
[[ $(cat "$RUNTIME/opened") == https://checks.example.com/runs/9081 ]] || fail "S opened $(cat "$RUNTIME/opened")"
echo "PASS a letter opens its link"

letters
wait_for "the letters did not come back" shown 6 2
run wtype -M shift -k d -m shift
copied() { [[ $(run timeout 2 wl-paste -n 2> /dev/null) == "$HOME_DIR/website/src/format.ts" ]]; }
wait_for "Shift+D did not copy the path" copied
echo "PASS Shift copies"

letters
wait_for "the letters did not come back" shown 6 3
run wtype -k Escape
run wtype -k c -k l -k e -k a -k r -k Return
wait_for "the shell got nothing after the letters" test -s "$RUNTIME/typed"
[[ $(cat "$RUNTIME/typed") == clear ]] || fail "the shell read '$(cat "$RUNTIME/typed")'"
run grim "$OUT/2-after.png"
sleep 0.5
letters
wait_for "links on an empty screen" shown 0 1
run grim "$OUT/3-none.png"
echo "PASS no letter reaches the shell, and every key does after them"
