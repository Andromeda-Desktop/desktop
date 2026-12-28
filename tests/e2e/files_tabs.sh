#!/usr/bin/env bash
# Files tabs and Open In. Fails when:
#   - one tab shows no strip, is wider than its name needs, or shows a close button that would close the window,
#   - a tab beside it changes its width,
#   - a right click on a tab opens no menu, or Duplicate Tab in it does not copy the tab,
#   - a drag along the strip does not move the tab, or a drag off it does not open the tab in a window of its own,
#   - a middle click does not close a tab, or closing another tab changes the shown one,
#   - Ctrl+Shift+T does not bring a closed tab back in its place with its history, or Alt+1 does not show the first,
#   - Ctrl+Enter does not open the selected folder in a new tab,
#   - Open In on a folder does not open it in a new tab, or in the other pane,
#   - a file held over a tab does not open that tab, or the tab is no drop target for its folder.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/files-tabs}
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

# One tab: the strip shows, without a close button.
wait_log 0 "geometry tab 0 " || fail "one tab shows no tab strip"
wait_log 0 "geometry tab-add " || fail "the strip has no + button"
read -r x _ <<< "$(at "tab 0")"; read -r x2 _ <<< "$(at "tab-add")"
((x2 - x < 100)) || fail "the only tab is stretched: its middle is $((x2 - x)) px before the + button"
! grep -q "geometry tab-close" "$LOG" || fail "the only tab has a close button"
m=$(mark); keys tap 102 tap 28 # Home, Enter
wait_log "$m" "geometry tab 0 beta " || fail "the only tab does not follow the folder"
keys mod alt tap 105 mod none
wait_log "$m" "geometry tab 0 alpha " || fail "the only tab does not go back with the folder"
settle

# Ctrl+Enter opens the selected folder in a tab beside this one; the menu's Duplicate Tab copies one.
P move $(at "item beta") click 272
m=$(mark); keys mod control tap 28 mod none
wait_log "$m" "tab new 2 of 2" || fail "Ctrl+Enter opened no tab"
wait_log "$m" "location $A/beta\$" || fail "Ctrl+Enter did not open beta"
settle
read -r x2 _ <<< "$(at "tab 0")"
((x2 - x <= 1 && x - x2 <= 1)) || fail "the first tab changed its width when a second one opened: its middle went from $x to $x2"
m=$(mark); P move $(at "tab 0") click 273
wait_log "$m" "menu tab 1\$" || fail "a right click on the first tab opened no menu"
settle; run grim "$OUT/1-tab-menu.png"
keys tap 108 tap 108 tap 28 # Down, Down, Enter: Duplicate Tab
wait_log "$m" "tab new 2 of 3" || fail "Duplicate Tab did not copy the first tab beside it"
settle
echo "pass menu" # alpha, alpha (shown), beta

# Dragged along the strip the first tab goes last; the shown one stays shown.
m=$(mark); read -r x y <<< "$(at "tab 0")"; read -r x2 _ <<< "$(at "tab 2")"
P move "$x" "$y" pause 60 press 272 pause 200 move $((x + 30)) "$y" pause 200 move $((x2 + 60)) "$((y + 4))" pause 400 release 272
wait_log "$m" "tab move 1 to 3" || fail "a drag along the strip did not move the tab"
settle; run grim "$OUT/2-moved.png"
echo "pass reorder" # alpha (shown), beta, alpha

# A middle click closes beta and the shown tab stays; Ctrl+Shift+T brings beta back; Alt+1 shows the first again.
m=$(mark); P move $(at "tab 1") click 274
wait_log "$m" "tab close, now 1 of 2" || fail "a middle click did not close the second tab"
m=$(mark); keys mod control+shift tap 20 mod none
wait_log "$m" "tab reopen 2 of 3" || fail "Ctrl+Shift+T did not reopen the tab in its place"
wait_log "$m" "location $A/beta\$" || fail "the reopened tab does not show beta"
keys mod alt tap 105 mod none
wait_log "$m" "location $A\$" || fail "the reopened tab lost its history"
m=$(mark); keys mod alt tap 2 mod none
wait_log "$m" "tab select 1 of 3" || fail "Alt+1 did not show the first tab"
settle
echo "pass close and reopen"

# Open In is the second row of a folder's menu: New Tab here, Other Pane further down.
open_in() { # rows below New Tab
  local m; m=$(mark); P move $(at "item delta") click 273
  wait_log "$m" "popup configured" || fail "the right click on delta opened no menu"
  settle
  keys tap 108 tap 108 tap 106 pause 300 $(for ((i = 0; i < $1; i++)); do echo tap 108; done)
  settle
}
m=$(mark); open_in 0; run grim "$OUT/3-open-in.png"; keys tap 28
wait_log "$m" "open in 0 $A/delta\$" || fail "Open In did not run New Tab"
wait_log "$m" "tab new 2 of 4" || fail "Open In › New Tab opened no tab"
m=$(mark); keys mod alt tap 2 mod none
wait_log "$m" "tab select 1 of 4" || fail "Alt+1 did not go back to the first tab"
settle

# A folder held over the second tab opens it; the end of the drag shows the first tab again.
read -r x y <<< "$(at "item omega")"
m=$(mark); P move "$x" "$y" pause 80 press 272 pause 200 move $((x + 20)) $((y - 10)) pause 200 move $((x + 40)) $((y - 40)) \
  pause 200 move $(at "tab 1") pause 450 release 272
wait_log "$m" "drop target $A/delta\$" || fail "a tab is no drop target for its folder"
settle
m=$(mark); P move $(at "item beta") pause 80 press 272 pause 200 move $((x + 20)) $((y - 10)) pause 200 move $((x + 40)) $((y - 40)) \
  pause 200 move $(at "tab 1") pause 1800 move $(at "tab-add") pause 400 release 272
wait_log "$m" "spring-load $A/delta\$" || fail "a folder held over a tab did not open the tab"
wait_log "$m" "tab select 2 of 4" || fail "the hold did not show the second tab"
wait_log "$m" "spring-load returns to $A\$" || fail "the end of the drag did not go back to the first tab"
settle
echo "pass drop"

m=$(mark); open_in 1; keys tap 28
wait_log "$m" "open in 1 $A/delta\$" || fail "Open In did not run Other Pane"
wait_log "$m" "split view on" || fail "Open In › Other Pane opened no second pane"
wait_log "$m" "location $A/delta\$" || fail "the other pane does not show delta"
# F3 while the pane still slides in would send it back out.
wait_log "$m" "geometry split" || fail "the other pane did not come to rest"
settle; run grim "$OUT/4-other-pane.png"
m=$(mark); keys tap 61
wait_log "$m" "split view off" || fail "F3 did not close the second pane"
settle
echo "pass open in"

# Dragged off the strip, the second tab gets a window of its own.
m=$(mark); keys mod control tap 20 mod none
wait_log "$m" "tab new 2 of 2" || fail "Ctrl+T opened no tab"
settle
m=$(mark); read -r x y <<< "$(at "tab 1")"
P move "$x" "$y" pause 60 press 272 pause 200 move "$x" $((y + 40)) pause 200 move "$x" $((y + 200)) pause 400 release 272
wait_log "$m" "tab to window $A/delta\$" || fail "a drag off the strip did not take the tab out"
two_windows() { [[ $(run "$ANDROMEDA" windows --json | jq -c "[.. | objects | select(.app_id? == \"$APP\")] | length") -eq 2 ]]; }
WAIT_S=5 wait_for "no second Files window opened" two_windows
run grim "$OUT/4-own-window.png"
echo "pass own window"
echo "pass files_tabs"
