#!/usr/bin/env bash
# Files FB-BASICS: org.freedesktop.FileManager1 (Firefox "Show in Folder", Chromium downloads). Fails when:
#   - `andromeda-files --service` opens a window before a request, or does not own the name,
#   - ShowItems does not open the folder with the item selected,
#   - Shift+Del does not ask before deleting, or Escape on that sheet deletes the file,
#   - ShowFolders does not open the folder,
#   - Add to Sidebar does not pin and save the folder, or a second one does not remove it,
#   - ShowItemProperties does not open Get Info for the item, or Get Info misses the snapshot version.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/files-filemanager1}
source "$(dirname "$0")/lib.sh"
FILES=${FILES:-$ROOT/apps/files/build/andromeda-files}
APP=dev.andromeda.Files
POINTER=$ROOT/compositor/build-debug/tests/pointer-client
HOME_DIR=$RUNTIME/home
SRC=$HOME_DIR/Work
boot_headless 1
mkdir -p "$OUT" "$SRC/Inner"
fail() { echo "FAIL: $*"; exit 1; }
echo x > "$SRC/report.txt"
# A snapper-style snapshot with an older report.txt: Get Info lists it under Previous Versions.
mkdir -p "$HOME_DIR/.snapshots/7/snapshot/Work"
echo "older text" > "$HOME_DIR/.snapshots/7/snapshot/Work/report.txt"
touch -d "3 days ago" "$HOME_DIR/.snapshots/7/snapshot/Work/report.txt"

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
run env DBUS_SESSION_BUS_ADDRESS="$BUS" HOME="$HOME_DIR" XDG_CONFIG_HOME="$HOME_DIR/.config" LC_ALL=C.UTF-8 \
  WAYLAND_DEBUG=client ANDROMEDA_LOG_LEVEL=debug "$FILES" --service > "$OUT/files.log" 2>&1 &

LOG=$OUT/files.log
mark() { wc -l < "$OUT/files.log"; }
request() {
  DBUS_SESSION_BUS_ADDRESS="$BUS" gdbus call --session --dest org.freedesktop.FileManager1 \
    --object-path /org/freedesktop/FileManager1 --method "org.freedesktop.FileManager1.$1" "$2" "$3" > /dev/null
}
call() { request "$1" "['$2']" ""; }
windows() { run "$ANDROMEDA" windows --json | jq "[.. | objects | select(.app_id? == \"$APP\")] | length"; }

poll_for 5 env DBUS_SESSION_BUS_ADDRESS="$BUS" gdbus introspect --session --dest org.freedesktop.FileManager1 \
  --object-path /org/freedesktop/FileManager1 > /dev/null 2>&1 || true
DBUS_SESSION_BUS_ADDRESS="$BUS" gdbus introspect --session --dest org.freedesktop.FileManager1 \
  --object-path /org/freedesktop/FileManager1 | grep -q ShowItemProperties || fail "the service does not own FileManager1"
[[ $(windows) -eq 0 ]] || fail "--service opened a window before a request"

m=$(mark); call ShowItems "file://$SRC/report.txt"
wait_log "$m" "location $SRC\$" || fail "ShowItems did not open $SRC"
wait_log "$m" "selected 1 of 1 in $SRC" || fail "ShowItems did not select report.txt"
# Shift+Del asks first; Escape keeps the file.
m=$(mark); run "$POINTER" 1280 720 keyboard-only mod shift tap 111 mod none > /dev/null
wait_log "$m" "ask delete 1 items" || fail "Shift+Del did not ask before deleting"
run "$POINTER" 1280 720 keyboard-only tap 1 > /dev/null
[[ -f $SRC/report.txt ]] || fail "Escape on the delete sheet deleted the file"

m=$(mark); call ShowFolders "file://$SRC/Inner"
wait_log "$m" "location $SRC/Inner" || fail "ShowFolders did not open Inner"

# Add to Sidebar (file.pin) on the selected folder, then again to remove it.
act() {
  DBUS_SESSION_BUS_ADDRESS="$BUS" gdbus call --session -d dev.andromeda.Files -o /dev/andromeda/Files \
    -m org.freedesktop.Application.ActivateAction "$1" '[]' '{}' > /dev/null
}
m=$(mark); call ShowItems "file://$SRC/Inner"
wait_log "$m" "selected 1 of 1 in $SRC\$" || fail "ShowItems did not select the Inner folder"
m=$(mark); act file.pin
wait_log "$m" "pinned 1 folders" || fail "Add to Sidebar did not pin Inner"
poll_for 5 grep -qs "$SRC/Inner" "$HOME_DIR/.local/share/andromeda/files/pins.json" || fail "the pin was not saved"
m=$(mark); act file.pin
wait_log "$m" "unpinned 1 folders" || fail "a second Add to Sidebar did not remove the pin"

m=$(mark); call ShowItemProperties "file://$SRC/report.txt"
wait_log "$m" "get info 1 items" || fail "ShowItemProperties did not open Get Info"
wait_log "$m" "previous versions 1" || fail "Get Info did not find the snapshot version of report.txt"
run "$ANDROMEDA" settle > /dev/null
run grim "$OUT/properties.png"

# One reveal request uses one activation and one fresh browser per parent, even for an already open folder.
echo x > "$SRC/second item"
echo x > "$SRC/Inner/third"
before=$(windows)
request ShowItems '[]' 'unused-startup'
request ShowItems "['', 'relative', 'file://elsewhere/a', 'file://$SRC/a%2Fb', 'file://$SRC/a%00b', 'file://$SRC/%zz']" 'unused-startup'
m=$(mark)
request ShowItems "['file://$SRC/report.txt', 'file://$SRC/Inner/third', 'file://$SRC/second%20item', 'file://localhost$SRC/./report.txt']" 'batch-startup'
wait_log "$m" "selected 2 of 2 in $SRC\$" || fail "ShowItems did not select the two distinct siblings together"
wait_log "$m" "selected 1 of 1 in $SRC/Inner\$" || fail "ShowItems lost the other parent"
run "$ANDROMEDA" settle > /dev/null
[[ $(windows) -eq $((before + 2)) ]] || fail "ShowItems opened extra or missing windows"
[[ $(grep -cE 'xdg_activation_v1.*\.activate\(' "$LOG") -eq 1 ]] || fail "expected one activation request"
grep -qE 'xdg_activation_v1.*\.activate\("batch-startup"' "$LOG" || fail "wrong startup id"

m=$(mark)
request ShowItems "['file://$SRC/gone']" ""
wait_log "$m" "selected 0 of 1 in $SRC\$" || fail "a missing item should still show its parent"
run "$ANDROMEDA" settle > /dev/null
[[ $(windows) -eq $((before + 3)) ]] || fail "a missing item lost its parent window"
[[ $(grep -cE 'xdg_activation_v1.*\.activate\(' "$LOG") -eq 1 ]] || fail "a tokenless request tried to activate"

# A link followed by .. resolves through its target; an unresolved parent must not reveal a local lookalike.
mkdir -p "$HOME_DIR/Other/sub"
ln -s "$HOME_DIR/Other/sub" "$SRC/link"
echo other > "$HOME_DIR/Other/report.txt"
m=$(mark)
request ShowItems "['file://$SRC/link/../report.txt', 'file://$SRC/link/../gone', 'file://$SRC/absent/../report.txt']" ""
wait_log "$m" "selected 1 of 2 in $HOME_DIR/Other\$" || fail "ShowItems collapsed .. across a symlink"
run "$ANDROMEDA" settle > /dev/null
[[ $(windows) -eq $((before + 4)) ]] || fail "an unresolved parent revealed a different item"

# Invalid bytes and the valid replacement character can have identical UTF-8 labels.
mkdir -p "$HOME_DIR/Labels"
touch "$HOME_DIR/Labels/"$'\xff' "$HOME_DIR/Labels/"$'\xef\xbf\xbd'
m=$(mark)
request ShowItems "['file://$HOME_DIR/Labels/%EF%BF%BD']" ""
wait_log "$m" "selected 1 of 1 in $HOME_DIR/Labels\$" || fail "ShowItems used a display label instead of the file name"
# A mixed reveal shows only the requested dotfiles, not their display-label twins or unrelated siblings.
mixed=$HOME_DIR/Mixed
mkdir -p "$mixed"
touch "$mixed/plain" "$mixed/.unrelated" "$mixed/."$'\xff' "$mixed/."$'\xef\xbf\xbd'
ln -s "$SRC/report.txt" "$mixed/.link"
m=$(mark)
request ShowItems "['file://$mixed/plain', 'file://$mixed/.link', 'file://$mixed/.%EF%BF%BD']" ""
wait_log "$m" "selected 3 of 3 in $mixed\$" || fail "mixed reveal omitted or confused hidden siblings"
run "$ANDROMEDA" settle > /dev/null
run grim "$OUT/mixed.png"
m=$(mark); act edit.invert-selection
wait_log "$m" 'selected 0 of 3$' || fail "reveal exposed unrelated hidden rows"
run "$ANDROMEDA" settle > /dev/null
m=$(mark); act edit.invert-selection
wait_log "$m" 'selected 1 of 1$' || fail "hidden rows survived clearing selection"
m=$(mark); call ShowItems "file://$mixed/plain"
wait_log "$m" "selected 1 of 1 in $mixed\$" || fail "a new request did not select the ordinary entry"
run "$ANDROMEDA" settle > /dev/null
m=$(mark); act edit.invert-selection
wait_log "$m" 'selected 0 of 1$' || fail "reveal changed the shared model or saved visibility"
act view.hidden
run "$ANDROMEDA" settle > /dev/null
m=$(mark); act edit.invert-selection
wait_log "$m" 'selected 5 of 5$' || fail "manual Show Hidden was suppressed"
act view.hidden
run "$ANDROMEDA" settle > /dev/null
m=$(mark); act edit.invert-selection
wait_log "$m" 'selected 0 of 1$' || fail "hidden exceptions survived a manual toggle"
echo "pass files_filemanager1"
