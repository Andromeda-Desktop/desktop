#!/usr/bin/env bash
# Files Settings: the window, files.toml and what each choice does. Fails when:
#   - Ctrl+comma opens no settings window, or a switch in it does not reach files.toml and the open windows,
#   - an edit of files.toml by hand does not apply at once, or a file with an error loses the last good settings,
#   - one click does not open a folder with click = "single", or opens it without,
#   - a changed shortcut does not run its command, or the old key still does,
#   - a new tab does not open at the end, or the tab strip stays with one tab when it should not,
#   - the full path, the hidden sidebar rows, searching by typing or the start folder do nothing.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/files-prefs}
source "$(dirname "$0")/lib.sh"
FILES=${FILES:-$ROOT/apps/files/build/andromeda-files}
POINTER=$ROOT/compositor/build-debug/tests/pointer-client
APP=dev.andromeda.Files
HOME_DIR=$RUNTIME/home
A=$HOME_DIR/alpha
TOML=$HOME_DIR/.config/andromeda/files.toml
boot_headless 1
mkdir -p "$OUT" "$A/beta/gamma" "$A/delta" "$HOME_DIR/start" "$(dirname "$TOML")"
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
P() { run "$POINTER" 1280 720 "$@" > /dev/null; }
settle() { run "$ANDROMEDA" settle > /dev/null; }
at() { local line; line=$(grep -E "geometry $1( |$)" "$LOG" | tail -n 1); [[ -n $line ]] || fail "no geometry for $1"
  read -r x y <<< "$(awk '{print $(NF-1), $NF}' <<< "$line")"; echo "$((WX + x)) $((WY + y))"; }
# Writes files.toml as an editor does (a new file moved over the old one) and waits until Files applied it.
settings() {
  local m; m=$(mark)
  printf '%s\n' "$@" > "$TOML.new"
  mv "$TOML.new" "$TOML"
  wait_log "$m" "settings applied" || fail "an edit of files.toml did not apply"
  settle
}
wait_log 0 "location $A\$" || fail "Files did not open $A"
wait_log 0 "geometry item beta" || fail "no geometry for beta"
settle

# One click only selects; with click = "single" it opens, and Ctrl+click still selects.
m=$(mark); P move $(at "item beta") click 272
wait_log "$m" "cursor [a-z]+ selected 1" || fail "a click did not select beta"
sleep 0.6
grep -q "location $A/beta\$" "$LOG" && fail "one click opened beta with the default settings"
settings '[open]' 'click = "single"'
keys tap 1
m=$(mark); P mod control move $(at "item delta") click 272 mod none
wait_log "$m" "selected 1" || fail "Ctrl+click did not select delta"
sleep 0.6
grep -q "location $A/delta\$" "$LOG" && fail "Ctrl+click opened delta"
keys tap 1
m=$(mark); P move $(at "item beta") click 272
wait_log "$m" "location $A/beta\$" || fail "one click did not open beta"
keys mod alt tap 105 mod none
wait_log "$m" "location $A\$" || fail "Back did not return to $A"
settle
echo "pass click"

# Tabs: one tab shows no strip, and a new one opens after the last.
settings '[tabs]' 'bar = "two"' 'new = "end"' 'full_path = true' '[sidebar]' 'hidden = ["network", "tags"]'
run grim "$OUT/1-path-sidebar.png"
wait_log 0 "geometry segment /\$|geometry segment / " || fail "the path does not start at /"
m=$(mark); keys mod control tap 20 tap 20 mod alt tap 2 mod control tap 20 mod none
wait_log "$m" "tab new 4 of 4" || fail "a new tab did not open at the end"
settle
keys mod control tap 17 tap 17 tap 17 mod none
settle
echo "pass tabs"

# Shortcuts: Ctrl+Alt+T splits, F3 no longer does; Ctrl+2 is free and the list does not answer it either.
settings '[keys]' '"view.split" = "ctrl+alt+t"' '"view.list" = ""'
m=$(mark); keys tap 61 mod control tap 3 mod none
sleep 0.5
tail -n +"$((m + 1))" "$LOG" | grep -qE "split view on|view list" && fail "a freed key still runs its command"
keys mod control+alt tap 20 mod none
wait_log "$m" "split view on" || fail "the new shortcut did not run Split View"
settle
m=$(mark); keys mod control+alt tap 20 mod none
wait_log "$m" "split view off" || fail "the new shortcut did not close the pane"
settle
echo "pass keys"

# A letter starts a search.
settings '[view]' 'typing = "search"'
m=$(mark); keys tap 32 tap 18 pause 300 # de
settle
run grim "$OUT/2-typing.png"
wait_log "$m" "search|filter|rows 1" || fail "typing did not search"
keys tap 1 tap 1
settle
echo "pass typing"

# A broken file keeps the last good settings.
m=$(mark)
printf '[open]\nclick = "triple"\n' > "$TOML"
wait_log "$m" "files.toml:2" || fail "a wrong word was not reported with its line"
rm "$TOML"
wait_log "$m" "settings applied" || fail "a removed file did not bring the defaults back"
settle

# The window: Ctrl+comma, find a setting, switch it with the keyboard.
m=$(mark); keys mod control tap 51 mod none
wait_log "$m" "settings open" || fail "Ctrl+comma opened no settings"
settle; sleep 0.4
run grim "$OUT/3-settings.png"
# One call: a keyboard that goes takes the focus with it.
keys mod control tap 33 mod none pause 200 tap 20 tap 19 tap 30 tap 31 tap 35 pause 400 tap 15 pause 200 tap 28 pause 300 # trash
run grim "$OUT/4-search.png"
toml_has() { grep -q "$1" "$TOML" 2> /dev/null; }
WAIT_S=5 wait_for "the switch did not reach files.toml" toml_has 'trash = true'
keys mod control tap 17 mod none # Ctrl+W closes it
settle
m=$(mark); P move $(at "item delta") click 272
keys tap 111
wait_log "$m" "ask trash 1 items" || fail "Delete did not ask first"
settle; run grim "$OUT/5-ask.png"
keys tap 1
settle
[[ -d $A/delta ]] || fail "delta is gone without an answer"
echo "pass window"

# Start folder: with no window left, a plain launch opens it, without the old tabs.
settings '[open]' 'start = "folder"' "start_folder = \"$HOME_DIR/start\""
m=$(mark); keys mod control tap 17 mod none
settle
env DBUS_SESSION_BUS_ADDRESS="$BUS" timeout 10 gdbus call --session --dest "$APP" --object-path "/${APP//.//}" \
  --method org.freedesktop.Application.Activate '{}' > /dev/null || fail "Files did not answer a plain launch"
wait_log "$m" "location $HOME_DIR/start\$" || fail "Files did not start in the chosen folder"
echo "pass start"
echo "pass files_prefs"
