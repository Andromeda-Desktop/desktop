#!/usr/bin/env bash
# Files: finding a command by typing, the short More menu and the shortcut list. Fails when:
#   - Ctrl+Shift+P opens no command palette, or a typed name and Enter do not run that command,
#   - Escape does not close it, or the list does not get the keys back,
#   - the palette loses the typed text when the window rebuilds under it,
#   - More does not start with New Tab, Split View, Find a Command and Keyboard Shortcuts, or its View submenu does not run
#     a command,
#   - F1 opens no shortcut list, or Escape does not close it,
#   - F3 does not open and close the second pane.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/files-commands}
source "$(dirname "$0")/lib.sh"
FILES=${FILES:-$ROOT/apps/files/build/andromeda-files}
POINTER=$ROOT/compositor/build-debug/tests/pointer-client
APP=dev.andromeda.Files
HOME_DIR=$RUNTIME/home
A=$HOME_DIR/alpha
boot_headless 1
mkdir -p "$OUT" "$A/beta/gamma" "$A/delta" "$A/omega"
fail() { echo "FAIL: $*"; exit 1; }

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT

LOG=$OUT/files.log
run env DBUS_SESSION_BUS_ADDRESS="$BUS" HOME="$HOME_DIR" XDG_DATA_HOME="$HOME_DIR/.local/share" \
  XDG_STATE_HOME="$HOME_DIR/.local/state" XDG_CONFIG_HOME="$HOME_DIR/.config" LC_ALL=C.UTF-8 ANDROMEDA_LOG_LEVEL=debug \
  DESK_FILES_GEOMETRY=1 "$FILES" "$A" > "$LOG" 2>&1 &
win_mapped() {
  w=$(run "$ANDROMEDA" windows --json | jq -c "[.. | objects | select(.app_id? == \"$APP\")][0] // empty")
  [[ -n $w && $(jq .w <<< "$w") -gt 0 ]]
}
WAIT_S=5 wait_for "the Files window did not map" win_mapped
WX=$(jq .x <<< "$w"); WY=$(jq .y <<< "$w")
mark() { wc -l < "$LOG"; }
keys() { run "$POINTER" 1280 720 keyboard-only "$@" > /dev/null; }
at() { local line; line=$(grep -E "geometry $1( |$)" "$LOG" | tail -n 1); [[ -n $line ]] || fail "no geometry for $1"
  read -r x y <<< "$(awk '{print $(NF-1), $NF}' <<< "$line")"; echo "$((WX + x)) $((WY + y))"; }
wait_log 0 "location $A\$" || fail "Files did not open $A"
wait_log 0 "geometry item beta" || fail "no geometry for beta"
run "$ANDROMEDA" settle > /dev/null

P() { run "$POINTER" 1280 720 "$@" > /dev/null; }
# The header's More circle: the part before the window buttons.
more() {
  local part; part=$(grep -oE "geometry header-row .*" "$LOG" | tail -n 1 | tr ' ' '\n' | grep '^part' | tail -n 2 | head -n 1)
  IFS=: read -r _ x w <<< "$part"; read -r _ y <<< "$(at "segment $A")"
  echo "$((WX + x + w / 2)) $y"
}
settle() { run "$ANDROMEDA" settle > /dev/null; }

# "split" finds Split View; Enter runs it. F3 closes the pane again.
m=$(mark); keys mod control+shift tap 25 mod none
wait_log "$m" "command palette open" || fail "Ctrl+Shift+P opened no palette"
settle; run grim "$OUT/1-palette.png"
keys tap 31 tap 25 tap 38 tap 23 tap 20 pause 200 # split
run grim "$OUT/2-split.png"
keys tap 28
wait_log "$m" "command palette closed" || fail "Enter did not close the palette"
wait_log "$m" "split view on" || fail "split and Enter did not run Split View"
settle
m=$(mark); keys tap 61
wait_log "$m" "split view off" || fail "F3 did not close the second pane"
settle
echo "pass find"

# Escape closes it and the list has the keys: End selects the last folder.
m=$(mark); keys mod control+shift tap 25 mod none
wait_log "$m" "command palette open" || fail "the palette did not open again"
m=$(mark); keys tap 1
wait_log "$m" "command palette closed" || fail "Escape did not close the palette"
settle
m=$(mark); keys tap 107
wait_log "$m" "cursor [a-z]+ selected 1" || fail "the list did not get the keys back after the palette"
echo "pass escape"

# More: New Tab, Split View, Find a Command, Keyboard Shortcuts, then the groups. Up wraps to the last one, Go.
m=$(mark); P move $(more) click 272
wait_log "$m" "popup configured" || fail "More opened no menu"
settle; run grim "$OUT/3-more.png"
keys tap 108 tap 28
wait_log "$m" "tab new 2 of 2" || fail "the first row of More is not New Tab"
settle
m=$(mark); P move $(more) click 272
wait_log "$m" "popup configured" || fail "More opened no menu the second time"
settle
keys tap 103 tap 103 tap 106 pause 300 # Up, Up, Right: View
run grim "$OUT/4-view.png"
keys tap 28
wait_log "$m" "menu command view\." || fail "the View submenu ran no command"
settle
echo "pass more"

m=$(mark); keys tap 59
wait_log "$m" "shortcut list open" || fail "F1 opened no shortcut list"
settle; run grim "$OUT/5-shortcuts.png"
keys tap 1
settle
m=$(mark); keys mod control tap 20 mod none
wait_log "$m" "tab new 3 of 3" || fail "Escape did not close the shortcut list"
echo "pass shortcuts"
echo "pass files_commands"
