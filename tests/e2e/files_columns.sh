#!/usr/bin/env bash
# Files list view: the header's columns and the folder sizes. Fails when:
#   - a drag of the line between two columns does not change their widths, or changes more than those two,
#   - a double click on the line does not give both their own width back,
#   - a drag of a title does not move its column, or sorts; a plain click no longer sorts,
#   - a new window or a new start has other columns,
#   - the Size column does not fill in what a folder holds, or does with folder_sizes = false.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/files-columns}
source "$(dirname "$0")/lib.sh"
FILES=${FILES:-$ROOT/apps/files/build/andromeda-files}
POINTER=$ROOT/compositor/build-debug/tests/pointer-client
APP=dev.andromeda.Files
HOME_DIR=$RUNTIME/home
A=$HOME_DIR/alpha
TOML=$HOME_DIR/.config/andromeda/files.toml
boot_headless 1
mkdir -p "$OUT" "$A/beta/deep" "$A/delta" "$HOME_DIR/other/inner" "$(dirname "$TOML")"
fail() { echo "FAIL: $*"; exit 1; }
head -c 3000000 /dev/zero > "$A/beta/deep/big.bin"
head -c 1000 /dev/zero > "$A/beta/small.bin"
echo note > "$A/note.txt"
head -c 5000 /dev/zero > "$HOME_DIR/other/inner/x.bin"

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
env_app=(env DBUS_SESSION_BUS_ADDRESS="$BUS" HOME="$HOME_DIR" XDG_DATA_HOME="$HOME_DIR/.local/share"
  XDG_STATE_HOME="$HOME_DIR/.local/state" XDG_CONFIG_HOME="$HOME_DIR/.config" LC_ALL=C.UTF-8)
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
drag() { P move "$1" "$2" pause 80 press 272 pause 200 move $((($1 * 3 + $3) / 4)) "$2" pause 200 move $((($1 + $3) / 2)) "$2" pause 200 \
  move "$3" "$2" pause 400 release 272; }
wait_log 0 "geometry item beta" || fail "Files did not list beta"
settle
# The log counts from the surface, which starts a resize band before the window.
M=$(grep -oE "geometry surface-margin [0-9]+" "$LOG" | tail -n 1 | awk '{print $NF}'); WX=$((WX - M)); WY=$((WY - M))
m=$(mark); keys mod control tap 3 mod none                        # Ctrl+2: the list
wait_log "$m" "geometry column-grip Date" || fail "the list's header has no lines to drag"
# The details pane leaves a small window no room for Kind: Alt+P closes it.
settle
if ! grep -q "geometry column-grip Kind" "$LOG"; then
  keys mod alt tap 25 mod none
  wait_log "$m" "geometry column-grip Kind" || fail "the list has no Kind column"
  settle
fi

# Folder sizes: every level counts, 3 001 000 bytes; an empty folder is 0.
wait_log "$m" "size $A/beta 3001000$" || fail "beta was not counted"
wait_log "$m" "size $A/delta 0$" || fail "delta was not counted"
settle; shot 1-sizes
echo "pass folder sizes"

# The line before Date takes room from the name, the one between Date and Size moves room between the two.
read -r gx gy <<< "$(at "column-grip Date")"
m=$(mark); drag "$gx" "$gy" $((gx - 40))
wait_log "$m" "list layout 0:[0-9]+ 1:0 2:0 3:0 4:0 5:0$" || fail "a drag beside the name changed no width, or another column's"
settle
read -r dx _ <<< "$(at "column-grip Date")"
[[ $dx -eq $((gx - 40)) ]] || fail "the line is at $dx, not at $((gx - 40)) where the pointer left it"
read -r sx _ <<< "$(at "column-grip Size")"
m=$(mark); drag "$sx" "$gy" $((sx - 30))
wait_log "$m" "list layout 0:[0-9]+ 1:[1-9][0-9]* 2:0 " || fail "a drag between Date and Size did not change both"
settle
read -r now _ <<< "$(at "column-grip Size")"
[[ $now -eq $((sx - 30)) ]] || fail "the Size line is at $now, not at $((sx - 30))"
read -r now _ <<< "$(at "column-grip Date")"
[[ $now -eq $dx ]] || fail "the Date line moved with the Size line"
shot 2-widths
m=$(mark); P move $((sx - 30)) "$gy" click 272 pause 80 click 272
wait_log "$m" "list layout 0:0 1:0 2:0 " || fail "a double click did not give the columns their own widths"
settle
echo "pass widths"

# Kind before Date: a drag of its title. It must not sort; a click must.
read -r kx ky <<< "$(at "sort-header Kind")"
read -r tx _ <<< "$(at "column-grip Date")"
m=$(mark)
P move "$kx" "$ky" pause 80 press 272 pause 80 move $((kx - 20)) "$ky" pause 60 move $((tx + 20)) "$ky" pause 700 release 272 &
sleep 0.6; run grim "$OUT/3-line.png"; wait $! || true
wait_log "$m" "list layout 2:0 0:0 1:0 3:0 4:0 5:0$" || fail "a drag of Kind did not move it before Date"
settle
read -r kn _ <<< "$(at "sort-header Kind")"
read -r dn dy <<< "$(at "sort-header Date")"
[[ $kn -lt $dn ]] || fail "Kind is not left of Date"
tail -n +"$((m + 1))" "$LOG" | grep -q "view saved" && fail "the drag sorted the list"
shot 4-order
m=$(mark); P move "$dn" "$dy" click 272
wait_log "$m" "view saved .*s=modified" || fail "a click on Date no longer sorts"
settle
echo "pass order"

# A new start has the same columns; with folder_sizes = false nothing is counted. The closed details pane is in this
# file too.
printf '[view]\nfolder_sizes = false\ndetails = false\n' > "$TOML"
sleep 1
pid=$("${env_app[@]}" gdbus call --session -d org.freedesktop.DBus -o /org/freedesktop/DBus \
  -m org.freedesktop.DBus.GetConnectionUnixProcessID "$APP" | grep -oE '[0-9]+,?\)' | grep -oE '[0-9]+')
kill "$pid"
gone() { ! kill -0 "$pid" 2> /dev/null; }
WAIT_S=5 wait_for "Files did not quit" gone
m=$(mark); start "$A"
wait_log "$m" "geometry sort-header Kind" 8 || fail "the folder did not open as a list again"
settle
read -r kn _ <<< "$(at "sort-header Kind")"
read -r dn _ <<< "$(at "sort-header Date")"
[[ $kn -lt $dn ]] || fail "a new start lost the order"
sleep 0.5
tail -n +"$((m + 1))" "$LOG" | grep -q "folder-sizes" && fail "folder_sizes = false still counts"
shot 5-restart
echo "pass restart"
echo "pass files_columns"
