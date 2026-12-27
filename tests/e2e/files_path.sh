#!/usr/bin/env bash
# Files: the folder path in the window header, and the sidebar toggle. Fails when:
#   - a click on a part of the path does not go to that folder,
#   - a click on the chevron after a part does not open the menu of its subfolders,
#   - a middle click on a part does not open it in a new tab,
#   - Ctrl+L, or a click on the end of the path (its empty part, or the current folder), does not turn the path into a text field in place,
#   - Tab does not complete a typed folder, or Enter after it does not go there, or the location keeps a trailing slash,
#   - Escape does not bring the path back, or a folder that does not exist changes the location,
#   - dragging a folder onto a part does not make that part the drop target,
#   - F9 does not hide the sidebar and show it again, or the header does not get the freed width.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/files-path}
source "$(dirname "$0")/lib.sh"
FILES=${FILES:-$ROOT/apps/files/build/andromeda-files}
POINTER=$ROOT/compositor/build-debug/tests/pointer-client
APP=dev.andromeda.Files
HOME_DIR=$RUNTIME/home
A=$HOME_DIR/alpha
boot_headless 1
mkdir -p "$OUT" "$A/beta/gamma" "$A/delta"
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
# The log counts from the surface, which starts a resize band before the window.
M=$(grep -oE "geometry surface-margin [0-9]+" "$LOG" | tail -n 1 | awk '{print $NF}'); WX=$((WX - M)); WY=$((WY - M))

action() { DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Files \
  -m org.freedesktop.Application.ActivateAction "$1" "@av ${2:-[]}" '@a{sv} {}' > /dev/null; }
seg() { at "segment $1"; }

# The parts: click goes there, the chevron after a part lists its subfolders, a middle click opens a tab.
m=$(mark); action go "[<'file://$A/beta'>]"
wait_log "$m" "location $A/beta\$" || fail "beta did not open"
wait_log "$m" "geometry segment $A/beta " || fail "the header shows no path"
run "$ANDROMEDA" settle > /dev/null
read -r x y <<< "$(seg "$A/beta")"; read -r px _ <<< "$(seg "$A")"
half=$(tail -n +"$((m + 1))" "$LOG" | grep -oE "geometry header-row .*" | tail -n 1 | grep -oE "title:[0-9]+:[0-9]+") || fail "no header geometry"
m=$(mark); run "$POINTER" 1280 720 move $(at "chevron $A") click 272 > /dev/null
wait_log "$m" "path menu $A 2\$" || fail "the chevron after alpha did not list beta and delta"
run grim "$OUT/1-menu.png"
keys tap 1
m=$(mark); run "$POINTER" 1280 720 move "$px" "$y" click 272 > /dev/null
wait_log "$m" "location $A\$" || fail "a click on alpha did not go there"
keys mod alt tap 105 mod none
wait_log "$m" "location $A/beta\$" || fail "Alt+Left did not come back to beta"
settle # the path is drawn again
m=$(mark); run "$POINTER" 1280 720 move $(seg "$A") click 274 > /dev/null
wait_log "$m" "tab new 2 of 2" || fail "a middle click on alpha opened no tab"
wait_log "$m" "location $A\$" || fail "the new tab is not on alpha"
echo "pass parts"

# The field, in place: Ctrl+L, a typed folder, Tab, Enter.
m=$(mark); keys mod control tap 38 mod none pause 200 tap 48 tap 18 pause 200 tap 15 pause 200 tap 28 # "be", Tab
wait_log "$m" "path field open $A/\$" || fail "Ctrl+L opened no field"
wait_log "$m" "location $A/beta\$" || fail "be, Tab, Enter did not open beta"
m=$(mark); keys mod control tap 38 mod none pause 200 tap 45 tap 45 tap 28 pause 200 # "xx": no such folder
run grim "$OUT/2-no-such-folder.png"
if tail -n +"$((m + 1))" "$LOG" | grep -q "file-browser.*location "; then fail "a folder that does not exist changed the location"; fi
m=$(mark); keys tap 1
wait_log "$m" "path field closed" || fail "Escape did not close the field"
m=$(mark); IFS=: read -r _ tx tw <<< "$half"
run "$POINTER" 1280 720 move $((WX + tx + tw - 6)) "$y" click 272 > /dev/null
wait_log "$m" "path field open" || fail "a click on the end of the path opened no field"
keys tap 1
wait_log "$m" "path field closed" || fail "Escape did not close the field the second time"
echo "pass field"

# A folder dragged onto a part of the path.
read -r x y <<< "$(at "item gamma")"
m=$(mark); run "$POINTER" 1280 720 move "$x" "$y" pause 80 press 272 pause 200 move $((x + 20)) $((y - 10)) pause 200 \
  move $((x + 40)) $((y - 40)) pause 200 move $(seg "$A") pause 450 release 272 > /dev/null
wait_log "$m" "drop target $A\$" || fail "alpha in the path is no drop target"
echo "pass drop"

# Split view: the header path is the active pane's, and a pane that closes takes nothing with it.
run "$ANDROMEDA" settle > /dev/null
m=$(mark); keys tap 61
wait_log "$m" "split active pane right" || fail "F3 opened no second pane"
m=$(mark); action go "[<'file://$HOME_DIR'>]"
wait_log "$m" "location $HOME_DIR\$" || fail "the right pane did not open home"
run "$ANDROMEDA" settle > /dev/null
m=$(mark); run "$POINTER" 1280 720 move $((WX + 400)) $((WY + 420)) click 272 > /dev/null
wait_log "$m" "split active pane left" || fail "a click did not make the left pane active"
run "$ANDROMEDA" settle > /dev/null
run grim "$OUT/3-split.png"
m=$(mark); run "$POINTER" 1280 720 move $(seg "$A") click 272 > /dev/null
wait_log "$m" "location $A\$" || fail "the header path did not follow the left pane"
m=$(mark); keys tap 61
wait_log "$m" "split view off" || fail "F3 did not close the second pane"
run "$ANDROMEDA" settle > /dev/null
echo "pass split"

# F9: the sidebar goes, the header takes its width, F9 brings it back.
title_x() { grep -oE "geometry header-row .*" "$LOG" | tail -n 1 | grep -oE "title:[0-9]+" | cut -d: -f2; }
before=$(title_x)
m=$(mark); keys tap 67
wait_log "$m" "sidebar hidden" || fail "F9 did not hide the sidebar"
moved() { (( $(title_x) < before )); }
WAIT_S=3 wait_for "the header kept its place without the sidebar" moved
run grim "$OUT/4-no-sidebar.png"
m=$(mark); keys tap 67
wait_log "$m" "sidebar shown" || fail "F9 did not bring the sidebar back"
echo "pass sidebar"
echo "pass files_path"
