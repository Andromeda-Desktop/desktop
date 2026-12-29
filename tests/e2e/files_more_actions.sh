#!/usr/bin/env bash
# Files everyday actions: New Empty File, Duplicate, Copy To, Move To and pasting a picture. Fails when:
#   - New Empty File makes no empty file, or does not take the next free name,
#   - Duplicate (also Ctrl+Shift+D) does not put a copy next to the file,
#   - Copy To or Move To does not open a folder dialog at the file's folder, or does not send the file to the choice,
#   - Cancel in that dialog moves something,
#   - Ctrl+V with a picture on the clipboard does not save that picture, or empties the clipboard's text into a file.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/files-more-actions}
source "$(dirname "$0")/lib.sh"
FILES=${FILES:-$ROOT/apps/files/build/andromeda-files}
FILEOPS=${FILEOPS:-$ROOT/system/target/debug/andromeda-fileops}
POINTER=$ROOT/compositor/build-debug/tests/pointer-client
APP=dev.andromeda.Files
HOME_DIR=$RUNTIME/home
SRC=$HOME_DIR/src
DST=$HOME_DIR/dst
boot_headless 1
mkdir -p "$OUT" "$SRC" "$DST"
fail() { echo "FAIL: $*"; exit 1; }
echo one > "$SRC/a.txt"
echo two > "$SRC/b.txt"

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
env_app=(env DBUS_SESSION_BUS_ADDRESS="$BUS" HOME="$HOME_DIR" XDG_DATA_HOME="$HOME_DIR/.local/share"
  XDG_STATE_HOME="$HOME_DIR/.local/state" XDG_CONFIG_HOME="$HOME_DIR/.config" LC_ALL=C.UTF-8)
"${env_app[@]}" XDG_RUNTIME_DIR="$RUNTIME" "$FILEOPS" > "$OUT/fileops.log" 2>&1 &
LOG=$OUT/files.log
run "${env_app[@]}" ANDROMEDA_LOG_LEVEL=debug DESK_FILES_GEOMETRY=1 "$FILES" "$SRC" > "$LOG" 2>&1 &
win_mapped() {
  w=$(run "$ANDROMEDA" windows --json | jq -c "[.. | objects | select(.app_id? == \"$APP\")][0] // empty")
  [[ -n $w && $(jq .w <<< "$w") -gt 0 ]]
}
WAIT_S=5 wait_for "the Files window did not map" win_mapped
WX=$(jq .x <<< "$w"); WY=$(jq .y <<< "$w")
WAIT_S=5
settle() { run "$ANDROMEDA" settle > /dev/null; }
mark() { wc -l < "$LOG"; }
keys() { run "$POINTER" 1280 720 keyboard-only "$@" > /dev/null; }
P() { run "$POINTER" 1280 720 "$@" > /dev/null; }
at() { local line; line=$(grep -E "geometry $1( |$)" "$LOG" | tail -n 1); [[ -n $line ]] || fail "no geometry for $1"
  read -r x y <<< "$(awk '{print $(NF-1), $NF}' <<< "$line")"; echo "$((WX + x)) $((WY + y))"; }
action() { # name [gvariant parameter list]
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Files \
    -m org.freedesktop.Application.ActivateAction "$1" "${2:-[]}" '{}' > /dev/null
}
# The listing is async: select again until the app logs one selected row.
select_name() {
  local m
  for _ in $(seq 40); do
    m=$(mark); action select "[<['$1']>]"
    wait_log "$m" "selected 1 of" 1 && return 0
  done
  fail "could not select $1"
}
gone() { [[ ! -e $1 ]]; }
wait_for "the daemon is not on the bus" \
  env DBUS_SESSION_BUS_ADDRESS="$BUS" gdbus introspect --session -d org.andromeda.FileOps1 -o /org/andromeda/FileOps1
wait_log 0 "geometry item a.txt" || fail "Files did not list a.txt"
settle

# New Empty File: a free name each time, and the name is ready to type over.
m=$(mark); action file.new-file
wait_log "$m" "new file New File$" || fail "New Empty File made nothing"
[[ -f "$SRC/New File" && ! -s "$SRC/New File" ]] || fail "New File is not an empty file"
wait_log "$m" "geometry item New File" || fail "New File is not in the list"
wait_log "$m" "rename New File$" || fail "New File is not ready to rename"
settle; shot 1-new-file
keys tap 1                                       # Escape keeps the name
m=$(mark); action file.new-file
wait_log "$m" "new file New File 2$" || fail "a second New Empty File did not take the next name"
# The field opens after the file is listed and selects it: an Escape or a selection before that is lost.
wait_log "$m" "rename New File 2$" || fail "New File 2 is not ready to rename"
settle; keys tap 1
echo "PASS new empty file"

select_name a.txt
action file.duplicate
wait_for "Duplicate made no copy" test -f "$SRC/a (copy).txt"
select_name b.txt
keys mod control+shift tap 32 mod none           # Ctrl+Shift+D
wait_for "Ctrl+Shift+D made no copy" test -f "$SRC/b (copy).txt"
cmp -s "$SRC/b.txt" "$SRC/b (copy).txt" || fail "the copy differs"
echo "PASS duplicate"

# The item's menu has the new rows.
settle
m=$(mark); P move $(at "item a.txt") click 273
sleep 0.5; settle; shot 2-menu
keys tap 1

# Copy To: a folder dialog that starts at the file's folder.
pick() { # command, name, picture
  select_name "$2"; m=$(mark)
  action "$1"
  wait_log "$m" "location $SRC\$" || fail "$1 opened no dialog at the file's folder"
  settle; shot "$3"
  sleep 0.8 # the dialog takes a yes only after a moment with the focus (app/consent_pause.h)
}
pick file.copy-to a.txt 3-copy-to
m=$(mark); action go "[<'$DST'>]"
wait_log "$m" "location $DST\$" || fail "the dialog did not go to dst"
action picker.accept
wait_for "Copy To did not copy a.txt" test -f "$DST/a.txt"
[[ -f $SRC/a.txt ]] || fail "Copy To took the original away"
settle
pick file.move-to b.txt 4-move-to
action picker.cancel
sleep 0.5; settle
[[ -f $SRC/b.txt && ! -e $DST/b.txt ]] || fail "Cancel moved b.txt"
pick file.move-to b.txt 4-move-to
m=$(mark); action go "[<'$DST'>]"
wait_log "$m" "location $DST\$" || fail "the dialog did not go to dst"
action picker.accept
wait_for "Move To did not move b.txt" test -f "$DST/b.txt"
wait_for "Move To left b.txt behind" gone "$SRC/b.txt"
settle
echo "PASS copy to, move to"

# Ctrl+V with a picture: a screenshot of this very test, byte for byte.
run wl-copy -t image/png < "$OUT/1-new-file.png"
m=$(mark); keys mod control tap 47 mod none
wait_log "$m" "pasted data $SRC/Pasted Image.png" || fail "Ctrl+V did not save the picture"
cmp -s "$OUT/1-new-file.png" "$SRC/Pasted Image.png" || fail "the saved picture differs"
settle; shot 5-pasted
keys tap 1
before=$(find "$SRC" -type f | wc -l)
run wl-copy -t text/plain "only text"
keys mod control tap 47 mod none
sleep 0.5; settle
[[ $(find "$SRC" -type f | wc -l) == "$before" ]] || fail "Ctrl+V made a file from copied text"
run wl-copy --clear
echo "PASS paste a picture"
