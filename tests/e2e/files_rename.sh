#!/usr/bin/env bash
# Files v2 FB1 (FILES-UX.md §2.5, §6): inline rename, New Folder and the app undo stack (D10).
# Fails when:
#   - F2 does not open the field on the selected item, or typing does not replace only the stem,
#   - F2 twice does not select the whole name, a "/" does not show the inline error,
#   - Tab does not rename and move to the next item, Escape does not cancel,
#   - the answer to a slow rename closes the field opened for another file,
#   - Ctrl+Z does not undo the rename, or Ctrl+Shift+N does not create "New Folder" in rename.
# Shots go to $OUT (default ./artifacts/files-rename).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/files-rename}
source "$(dirname "$0")/lib.sh"
FILEOPS=${FILEOPS:-$ROOT/system/target/debug/andromeda-fileops}
POINTER=$ROOT/compositor/build-debug/tests/pointer-client
APP=dev.andromeda.Files
HOME_DIR=$RUNTIME/home
SRC=$HOME_DIR/Work
boot_headless 1
mkdir -p "$OUT"

fail() { echo "FAIL: $*"; exit 1; }
mkdir -p "$SRC"
for f in kilo.txt lima.txt mike.txt report.final.pdf; do echo "$f" > "$SRC/$f"; done

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
ENVS=(DBUS_SESSION_BUS_ADDRESS="$BUS" HOME="$HOME_DIR" XDG_DATA_HOME="$HOME_DIR/.local/share"
  XDG_STATE_HOME="$HOME_DIR/.local/state" XDG_CONFIG_HOME="$HOME_DIR/.config" LC_ALL=C.UTF-8)
spawn env "${ENVS[@]}" "$FILEOPS" > "$OUT/fileops.log" 2>&1
FILEOPS_PID=$!
run env "${ENVS[@]}" ANDROMEDA_LOG_LEVEL=debug "$FILES" "$SRC" > "$OUT/files.log" 2>&1 &

win() { run "$ANDROMEDA" windows --json | jq -c "[.. | objects | select(.app_id? == \"$APP\")][0] // empty"; }
win_mapped() { w=$(win); [[ -n $w && $(jq .w <<< "$w") -gt 0 ]]; }
WAIT_S=5 wait_for "the Files window did not map" win_mapped
run "$ANDROMEDA" settle > /dev/null

LOG=$OUT/files.log
wait_file() {
  poll_for 4 eval "$1"
}
mark() { wc -l < "$OUT/files.log"; }
keys() { run "$POINTER" 1280 720 keyboard-only "$@" > /dev/null; }
# evdev codes: F2 60, Enter 28, Tab 15, Esc 1, slash 53, z 44, n 49, letters below.
type_word() {
  local args=() ch
  declare -A code=([a]=30 [b]=48 [c]=46 [d]=32 [e]=18 [f]=33 [g]=34 [h]=35 [i]=23 [j]=36 [k]=37 [l]=38 [m]=50
    [n]=49 [o]=24 [p]=25 [q]=16 [r]=19 [s]=31 [t]=20 [u]=22 [v]=47 [w]=17 [x]=45 [y]=21 [z]=44 [/]=53)
  for ((i = 0; i < ${#1}; i++)); do
    ch=${1:i:1}
    args+=(tap "${code[$ch]}")
  done
  keys "${args[@]}"
}

wait_log 0 "location $SRC" || fail "the window did not list $SRC"
wait_log 0 "first frame" || fail "the window drew no first frame"
shot 0-start

# Stem only: report.final.pdf -> plan.pdf.
m=$(mark); type_word rep
wait_log "$m" "cursor report.final.pdf " || fail "type-ahead did not reach report.final.pdf"
sleep 1.1
m=$(mark); keys tap 60
wait_log "$m" "rename report.final.pdf" || fail "F2 did not open the rename field"
shot 1-field
type_word plan
m=$(mark); keys tap 28
wait_file '[[ -f $SRC/plan.pdf && ! -e $SRC/report.final.pdf ]]' || fail "the stem rename did not give plan.pdf"

# Undo (D10).
m=$(mark); keys mod control tap 44 mod none
wait_file '[[ -f $SRC/report.final.pdf && ! -e $SRC/plan.pdf ]]' || fail "Ctrl+Z did not undo the rename"

# F2 twice = the whole name; "/" = inline error; Escape cancels.
sleep 1.1
m=$(mark); type_word ki
wait_log "$m" "cursor kilo.txt " || fail "type-ahead did not reach kilo.txt"
sleep 1.1
m=$(mark); keys tap 60
wait_log "$m" "rename kilo.txt" || fail "F2 did not open the field on kilo.txt"
keys tap 60
type_word a/b
m=$(mark); keys tap 28
wait_log "$m" "rename error" || fail "a / did not show the inline error"
shot 2-error
keys tap 1
[[ -f $SRC/kilo.txt ]] || fail "Escape did not keep kilo.txt"

# Tab renames and moves on: kilo.txt -> kz.txt, then the field opens on lima.txt.
sleep 1.1
m=$(mark); type_word ki
wait_log "$m" "cursor kilo.txt " || fail "type-ahead did not reach kilo.txt again"
sleep 1.1
m=$(mark); keys tap 60
wait_log "$m" "rename kilo.txt" || fail "F2 did not open the field the second time"
type_word kz
m=$(mark); keys tap 15
wait_log "$m" "rename lima.txt" || fail "Tab did not move the field to lima.txt"
wait_file '[[ -f $SRC/kz.txt ]]' || fail "Tab did not rename kilo.txt to kz.txt"
keys tap 1

# An answer that comes late (a slow drive) leaves the field that was opened meanwhile alone.
sleep 1.1
m=$(mark); type_word kz
wait_log "$m" "cursor kz.txt " || fail "type-ahead did not reach kz.txt"
kill -STOP "$FILEOPS_PID"
sleep 1.1
m=$(mark); keys tap 60
wait_log "$m" "rename kz.txt" || fail "F2 did not open the field on kz.txt"
type_word late
keys tap 28 tap 1
sleep 1.1
m=$(mark); type_word li
wait_log "$m" "cursor lima.txt " || fail "type-ahead did not reach lima.txt"
sleep 1.1
m=$(mark); keys tap 60
wait_log "$m" "rename lima.txt" || fail "F2 did not open the field on lima.txt"
type_word lo
kill -CONT "$FILEOPS_PID"
wait_file '[[ -f $SRC/late.txt ]]' || fail "the slow rename did not end"
run "$ANDROMEDA" settle > /dev/null
type_word ng
keys tap 28
wait_file '[[ -f $SRC/long.txt && ! -e $SRC/lima.txt ]]' || fail "the answer to an earlier rename took the open field away"

# New Folder opens in rename.
m=$(mark); keys mod control+shift tap 49 mod none
wait_file '[[ -d "$SRC/New Folder" ]]' || fail "Ctrl+Shift+N did not create New Folder"
wait_log "$m" "rename New Folder" || fail "the new folder did not open in rename"
type_word drafts
keys tap 28
wait_file '[[ -d $SRC/drafts && ! -e "$SRC/New Folder" ]]' || fail "the new folder was not renamed to drafts"
# A name that is taken, also by a link to nothing, is numbered.
ln -s nowhere "$SRC/New Folder"
m=$(mark); keys mod control+shift tap 49 mod none
wait_file '[[ -d "$SRC/New Folder 2" ]]' || fail "New Folder beside a taken name is not New Folder 2"
wait_log "$m" "rename New Folder 2" || fail "the numbered folder did not open in rename"
keys tap 1
shot 3-end
echo "pass files_rename"
