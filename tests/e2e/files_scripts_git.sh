#!/usr/bin/env bash
# Files scripts and git marks. Fails when:
#   - Open Scripts Folder does not make the folder and open it in a tab,
#   - an executable file in it is no row under Actions, or a run does not get the selected file and the folder,
#   - a script that fails says nothing,
#   - git marks show without git_marks = true, or miss a changed or a new file, or do not follow a commit,
#     or stay when the setting is off again.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/files-scripts-git}
source "$(dirname "$0")/lib.sh"
FILES=${FILES:-$ROOT/apps/files/build/andromeda-files}
POINTER=$ROOT/compositor/build-debug/tests/pointer-client
APP=dev.andromeda.Files
HOME_DIR=$RUNTIME/home
A=$HOME_DIR/project
SCRIPTS=$HOME_DIR/.local/share/andromeda-files/scripts
TOML=$HOME_DIR/.config/andromeda/files.toml
boot_headless 1
mkdir -p "$OUT" "$A/src" "$(dirname "$TOML")"
fail() { echo "FAIL: $*"; exit 1; }
git() { env HOME="$HOME_DIR" GIT_CONFIG_NOSYSTEM=1 git -C "$A" -c user.name=e2e -c user.email=e2e@example.invalid "$@" > /dev/null; }
echo one > "$A/changed.txt"
echo one > "$A/same.txt"
echo one > "$A/src/inner.txt"
git init -b main
git add .
git commit -m first
echo two >> "$A/changed.txt"
echo new > "$A/new.txt"
echo two >> "$A/src/inner.txt"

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
settle() { run "$ANDROMEDA" settle > /dev/null; }
keys() { run "$POINTER" 1280 720 keyboard-only "$@" > /dev/null; }
P() { run "$POINTER" 1280 720 "$@" > /dev/null; }
at() { local line; line=$(grep -E "geometry $1( |$)" "$LOG" | tail -n 1); [[ -n $line ]] || fail "no geometry for $1"
  read -r x y <<< "$(awk '{print $(NF-1), $NF}' <<< "$line")"; echo "$((WX + x)) $((WY + y))"; }
action() { # name [gvariant parameter list]
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Files \
    -m org.freedesktop.Application.ActivateAction "$1" "${2:-[]}" '{}' > /dev/null
}
wait_log 0 "geometry item changed.txt" || fail "Files did not list the project"
settle

# Off by default; on, the marks and the branch show, and a commit takes them away.
grep -q "\[git\]" "$LOG" && fail "git ran without git_marks = true"
m=$(mark); printf '[view]\ngit_marks = true\n' > "$TOML"
wait_log "$m" "status $A: branch main new 1 changed 2 conflicts 0" || fail "the marks do not say what git says"
settle; shot 1-marks
m=$(mark); echo three >> "$A/same.txt"
wait_log "$m" "status $A: branch main new 1 changed 3 " || fail "the marks did not follow a changed file"
m=$(mark); git add . ; git commit -m second
wait_log "$m" "status $A: branch main new 0 changed 0 " || fail "the marks did not follow a commit"
settle; shot 2-clean
m=$(mark); echo four >> "$A/same.txt"
wait_log "$m" "git marks 1 in $A" || fail "a change after the commit has no mark"
m=$(mark); : > "$TOML"
wait_log "$m" "git marks 0 in $A" || fail "the marks stay after git_marks is taken out"
echo "pass git marks"

# The folder for scripts, then two scripts: one leaves a note, one fails.
m=$(mark); action go.scripts
wait_log "$m" "location $SCRIPTS\$" || fail "Open Scripts Folder did not open it"
[[ -d $SCRIPTS ]] || fail "there is no scripts folder"
settle; shot 3-folder
printf '#!/bin/sh\necho "$PWD $1" > "%s/ran"\n' "$HOME_DIR" > "$SCRIPTS/Leave a note.sh"
printf '#!/bin/sh\nexit 4\n' > "$SCRIPTS/Oops.sh"
echo "not runnable" > "$SCRIPTS/notes.txt"
chmod +x "$SCRIPTS"/*.sh
m=$(mark); action go "[<'$A'>]"
wait_log "$m" "location $A\$" || fail "Files did not go back to the project"
settle
# Actions is the row over the tags and Trash: Up twice from the bottom, Right opens it on its first row.
menu() {
  m=$(mark); P move $(at "item same.txt") click 273
  wait_log "$m" "popup configured" || fail "the right click did not open the item menu"
  settle; keys tap 103 tap 103 tap 106 pause 300; settle
}
menu; run grim "$OUT/4-actions.png"
keys tap 28
wait_log "$m" "script Leave a note on 1 items" || fail "the first row under Actions is not the script"
wait_log "$m" "script Leave a note ended with 0" || fail "the script did not end well"
[[ $(cat "$HOME_DIR/ran" 2> /dev/null) == "$A $A/same.txt" ]] || fail "the script got: $(cat "$HOME_DIR/ran" 2> /dev/null)"
settle
menu; keys tap 108 tap 28
wait_log "$m" "script Oops ended with 4" || fail "the second script did not run"
settle; shot 5-failed
echo "pass scripts"
echo "pass files_scripts_git"
