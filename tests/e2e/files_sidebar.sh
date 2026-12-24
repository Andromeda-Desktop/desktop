#!/usr/bin/env bash
# Files sidebar and split view: widths, hidden and pinned rows, and what comes back. Fails when:
#   - a drag on the sidebar's edge does not set its width, a double click does not set it back, or it goes past its limits,
#   - a drag on the split view's divider does not move it, a double click does not make the panes equal,
#   - Hide from Sidebar in a row's menu does not hide the row,
#   - a folder dropped between two favourites gets no row there, or is moved; its middle still takes the drop,
#   - a plain launch does not bring back the split view with both folders, the widths and the hidden rows.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/files-sidebar}
source "$(dirname "$0")/lib.sh"
FILES=${FILES:-$ROOT/apps/files/build/andromeda-files}
FILEOPS=${FILEOPS:-$ROOT/system/target/debug/andromeda-fileops}
POINTER=$ROOT/compositor/build-debug/tests/pointer-client
APP=dev.andromeda.Files
HOME_DIR=$RUNTIME/home
A=$HOME_DIR/alpha
STATE=$HOME_DIR/.local/state/andromeda
TOML=$HOME_DIR/.config/andromeda/files.toml
boot_headless 1
mkdir -p "$OUT" "$A/beta" "$A/delta" "$A/omega" "$HOME_DIR/.config"
fail() { echo "FAIL: $*"; exit 1; }

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
env_app=(env DBUS_SESSION_BUS_ADDRESS="$BUS" HOME="$HOME_DIR" XDG_DATA_HOME="$HOME_DIR/.local/share"
  XDG_STATE_HOME="$HOME_DIR/.local/state" XDG_CONFIG_HOME="$HOME_DIR/.config" LC_ALL=C.UTF-8)
"${env_app[@]}" XDG_RUNTIME_DIR="$RUNTIME" "$FILEOPS" > "$OUT/fileops.log" 2>&1 &
LOG=$OUT/files.log
: > "$LOG"
start() { run "${env_app[@]}" ANDROMEDA_LOG_LEVEL=debug DESK_FILES_GEOMETRY=1 "$FILES" "$@" >> "$LOG" 2>&1 & }
win_mapped() {
  w=$(run "$ANDROMEDA" windows --json | jq -c "[.. | objects | select(.app_id? == \"$APP\")][0] // empty")
  [[ -n $w && $(jq .w <<< "$w") -gt 0 ]]
}
start "$A"
WAIT_S=5 wait_for "the Files window did not map" win_mapped
WX=$(jq .x <<< "$w"); WY=$(jq .y <<< "$w")
mark() { wc -l < "$LOG"; }
settle() { run "$ANDROMEDA" settle > /dev/null; }
keys() { run "$POINTER" 1280 720 keyboard-only "$@" > /dev/null; }
P() { run "$POINTER" 1280 720 "$@" > /dev/null; }
at() { local line; line=$(grep -E "geometry $1( |$)" "$LOG" | tail -n 1); [[ -n $line ]] || fail "no geometry for $1"
  read -r x y <<< "$(awk '{print $(NF-1), $NF}' <<< "$line")"; echo "$((WX + x)) $((WY + y))"; }
drag() { # from x y, to x y: steps past the start threshold, a rest, the drop
  P move "$1" "$2" pause 80 press 272 pause 200 move $((($1 * 3 + $3) / 4)) $((($2 * 3 + $4) / 4)) pause 200 \
    move $((($1 + $3) / 2)) $((($2 + $4) / 2)) pause 200 move "$3" "$4" pause 450 release 272
}
wait_log 0 "geometry item beta" || fail "Files did not list beta"
settle
# The log counts from the surface, which starts a resize band before the window.
M=$(grep -oE "geometry surface-margin [0-9]+" "$LOG" | tail -n 1 | awk '{print $NF}'); WX=$((WX - M)); WY=$((WY - M))

# A row's centre is the sidebar's, 120 px from its edge.
read -r px _ <<< "$(at "place Recents")"
edge=$((px + 120))
m=$(mark); drag "$edge" 400 $((edge + 60)) 400
wait_log "$m" "sidebar width 300$" || fail "a drag did not make the sidebar 300 wide"
settle; shot 1-wide
m=$(mark); drag $((edge + 60)) 400 $((edge - 200)) 400
wait_log "$m" "sidebar width 180$" || fail "the sidebar went under its least width"
m=$(mark); P move $((edge - 60)) 400 click 272 pause 80 click 272
wait_log "$m" "sidebar width 240$" || fail "a double click did not set the width back"
m=$(mark); drag "$edge" 400 $((edge + 30)) 400
wait_log "$m" "sidebar width 270$" || fail "a second drag did not set the width"
settle
echo "pass sidebar width"

# Hide a row from its menu.
hide() { m=$(mark); P move $(at "place Network") click 273 pause 400; settle; keys tap 103 tap 28; }
hide
wait_log "$m" "sidebar hides network" || fail "Hide from Sidebar did nothing"
hidden() { grep -q 'network' "$TOML" 2> /dev/null; }
WAIT_S=5 wait_for "the hidden row is not in files.toml" hidden
settle; shot 2-hidden
tail -n +"$((m + 1))" "$LOG" | grep -q "geometry place This PC" && tail -n 40 "$LOG" | grep -q "geometry place Network" \
  && fail "Network still shows"
echo "pass hide"

# A folder dropped at the lower edge of Starred gets the row under it; the folder stays where it is.
read -r sx sy <<< "$(at "place Starred")"
m=$(mark); drag $(at "item beta") "$sx" $((sy + 12))
wait_log "$m" "drop target pin" || fail "the favourites took no folder"
wait_log "$m" "drop pins 1 folders" || fail "the drop did not pin beta"
wait_log "$m" "geometry place beta" || fail "beta has no sidebar row"
[[ -d $A/beta ]] || fail "the drop moved beta"
settle
read -r bx by <<< "$(at "place beta")"
read -r ox oy <<< "$(at "item delta")"
m=$(mark)
P move "$ox" "$oy" pause 80 press 272 pause 200 move $((ox - 20)) $((oy + 20)) pause 200 move "$bx" $((by + 40)) pause 200 \
  move "$bx" $((by - 13)) pause 1200 release 272 &
wait_log "$m" "drop target pin before $A/beta" || fail "the top edge of beta's row is no place for a row"
sleep 0.3; run grim "$OUT/3-line.png"
wait_log "$m" "drop pins 1 folders" || fail "the drop did not pin delta"
settle
m=$(mark); drag $(at "item omega") $(at "place beta")
wait_log "$m" "drop target $A/beta\$" || fail "the middle of a favourite no longer takes files into it"
in_beta() { [[ -d $A/beta/omega ]]; }
WAIT_S=5 wait_for "omega did not go into beta" in_beta
settle; shot 4-pinned
echo "pass pin"

# Split view: the divider moves, each pane keeps 200 px, a double click makes the panes equal.
m=$(mark); keys tap 61                                             # F3
wait_log "$m" "split view on" || fail "F3 opened no second pane"
wait_log "$m" "geometry split " || fail "the second pane did not come to rest"
settle
read -r mx my <<< "$(at split)"
m=$(mark); drag "$mx" "$my" $((mx - 70)) "$my"
wait_log "$m" "split share 0\.[1-4]" || fail "a drag did not move the divider"
wait_log "$m" "geometry split " || fail "the panes did not follow the divider"
settle; shot 5-split
m=$(mark); P move $(at split) click 272 pause 80 click 272
wait_log "$m" "split share 0\.50" || fail "a double click did not make the panes equal"
settle
read -r mx my <<< "$(at split)"
m=$(mark); drag "$mx" "$my" $((mx - 70)) "$my"
wait_log "$m" "split share 0\.[1-4]" || fail "a second drag did not move the divider"
m=$(mark); action_go() { "${env_app[@]}" gdbus call --session -d "$APP" -o /dev/andromeda/Files \
  -m org.freedesktop.Application.ActivateAction go "[<'$1'>]" '{}' > /dev/null; }
action_go "$A/beta"
wait_log "$m" "location $A/beta\$" || fail "the right pane did not go to beta"
settle
echo "pass divider"

# A new start brings all of it back.
sleep 1
pid=$("${env_app[@]}" gdbus call --session -d org.freedesktop.DBus -o /org/freedesktop/DBus \
  -m org.freedesktop.DBus.GetConnectionUnixProcessID "$APP" | grep -oE '[0-9]+\)?,?\)' | grep -oE '[0-9]+')
kill "$pid"
gone() { ! kill -0 "$pid" 2> /dev/null; }
WAIT_S=5 wait_for "Files did not quit" gone
m=$(mark); start
wait_log "$m" "split view restored" 8 || fail "the split view did not come back"
wait_log "$m" "location $A/beta\$" || fail "the right pane is not on beta"
wait_log "$m" "geometry split " || fail "there is no divider"
wait_log "$m" "split active pane right" || fail "the right pane is not the active one"
# Files logs all of this before its window is on screen, and a key sent before that reaches no window.
WAIT_S=8 wait_for "the Files window did not come back" win_mapped
settle; shot 6-back
tail -n +"$((m + 1))" "$LOG" | grep -q "geometry place Network" && fail "the hidden row came back"
read -r nx _ <<< "$(at "place Recents")"
[[ $nx -eq $((px + 15)) ]] || fail "the sidebar is not 270 wide (a row's centre is at $nx, not $((px + 15)))"
m=$(mark); keys tap 61
wait_log "$m" "split view off" || fail "F3 did not close a pane"
echo "pass restore"
echo "pass files_sidebar"
