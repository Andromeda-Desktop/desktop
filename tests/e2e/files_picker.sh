#!/usr/bin/env bash
# Files P3: the FileChooser portal. A GTK 4 app (gtk_file_dialog.py, GDK_DEBUG=portals) opens Gtk.FileDialog;
# xdg-desktop-portal routes it to `andromeda-files --picker` (andromeda-files.portal). Fails when:
#   - the picker window does not map for OpenFile, or the app does not get back the chosen file,
#   - the "*.txt" filter shows note.png, or the picker does not let the app pick note.txt,
#   - SaveFile does not return <folder>/<typed name>, or Cancel does not end the dialog as cancelled,
#   - Space on note.txt does not send ShowFile to the previewer (a windowless mock), or a second Space does not close it.
# Writes the picker, portal and client logs to $OUT (default ./artifacts/files-picker).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/files-picker}
source "$(dirname "$0")/lib.sh"
FILES=${FILES:-$ROOT/apps/files/build/andromeda-files}
PORTAL=${PORTAL:-/usr/lib/xdg-desktop-portal}
FILEOPS=${FILEOPS:-$ROOT/system/target/debug/andromeda-fileops}
CLIENT=$ROOT/tests/e2e/gtk_file_dialog.py
PICKER=dev.andromeda.Files.Picker
HOME_DIR=$RUNTIME/home
DOCS=$HOME_DIR/docs
boot_headless 1

fail() { echo "FAIL: $*"; exit 1; }
mkdir -p "$DOCS" "$RUNTIME/portals" "$HOME_DIR/.config/xdg-desktop-portal"
echo text > "$DOCS/note.txt"
printf 'png' > "$DOCS/note.png"
cp "$ROOT/apps/files/data/andromeda-files.portal" "$RUNTIME/portals/"
printf '[preferred]\ndefault=none\norg.freedesktop.impl.portal.FileChooser=andromeda-files\n' \
  > "$HOME_DIR/.config/xdg-desktop-portal/andromeda-portals.conf"

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
env_all=(env DBUS_SESSION_BUS_ADDRESS="$BUS" HOME="$HOME_DIR" XDG_CONFIG_HOME="$HOME_DIR/.config"
  XDG_DATA_HOME="$HOME_DIR/.local/share" XDG_STATE_HOME="$HOME_DIR/.local/state" XDG_CURRENT_DESKTOP=andromeda)

# A windowless previewer: Space in the picker reaches Quick Look, and focus stays in the picker.
DBUS_SESSION_BUS_ADDRESS="$BUS" python3 -I "$ROOT/tests/e2e/mock_previewer.py" "$OUT/previewer.log" > "$OUT/previewer.out" 2>&1 &
POINTER=$ROOT/compositor/build-debug/tests/pointer-client
keys() { run "$POINTER" 1280 720 keyboard-only "$@" > /dev/null; }

run "${env_all[@]}" "$FILEOPS" > "$OUT/fileops.log" 2>&1 &
run "${env_all[@]}" ANDROMEDA_LOG_LEVEL=debug DESK_FILES_GEOMETRY=1 "$FILES" --picker > "$OUT/picker.log" 2>&1 &
spawn "${env_all[@]}" XDG_DESKTOP_PORTAL_DIR="$RUNTIME/portals" "$PORTAL" --verbose > "$OUT/portal.log" 2>&1
PORTAL_PID=$!

WAIT_S=5
on_bus() { DBUS_SESSION_BUS_ADDRESS=$BUS gdbus introspect --session -d "$1" -o "$2" > /dev/null 2>&1; }
wait_for "the daemon is not on the bus" on_bus org.andromeda.FileOps1 /org/andromeda/FileOps1
wait_for "the picker is not on the bus" on_bus org.freedesktop.impl.portal.desktop.andromeda.Files /org/freedesktop/portal/desktop
wait_for "xdg-desktop-portal is not on the bus" on_bus org.freedesktop.portal.Desktop /org/freedesktop/portal/desktop

win() { run "$ANDROMEDA" windows --json | jq -c "[.. | objects | select(.app_id? == \"$PICKER\")][0] // empty"; }
mapped() { local w; w=$(win); [[ -n $w && $(jq .w <<< "$w") -gt 0 ]]; }
unmapped() { [[ -z $(win) ]]; }
action() { # name [gvariant parameter list]
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$PICKER" -o /dev/andromeda/Files/Picker \
    -m org.freedesktop.Application.ActivateAction "$1" "@av ${2:-[]}" '@a{sv} {}' > /dev/null
}
# The listing is async: select again until the picker logs the selection with the expected count.
select_names() { # count, names gvariant
  local before
  for _ in $(seq 40); do
    before=$(wc -l < "$OUT/picker.log")
    action select "[<$2>]"
    sleep 0.05
    grep -q "selected $1 of " < <(tail -n +"$((before + 1))" "$OUT/picker.log") && return 0
  done
  fail "could not select $2 (wanted $1)"
}
client() { # name, mode, args...
  local name=$1; shift
  run "${env_all[@]}" GDK_DEBUG=portals GTK_A11Y=none python3 "$CLIENT" "$@" > "$OUT/client-$name.log" 2>&1 &
  wait_for "the picker window did not map ($name)" mapped
  run "$ANDROMEDA" settle > /dev/null
}
result() { # name
  wait_for "the client got no answer ($1)" grep -qE "^(RESULT|CANCELLED)" "$OUT/client-$1.log"
  grep -E "^(RESULT|CANCELLED)" "$OUT/client-$1.log"
}

LOG=$OUT/picker.log
mark() { wc -l < "$LOG"; }
point() {
  local x y w
  w=$(win)
  read -r x y < <(grep -E "geometry $1 " "$LOG" | tail -1 | awk '{print $(NF-1), $NF}')
  run "$POINTER" 1280 720 move "$(( $(jq .x <<< "$w") + x ))" "$(( $(jq .y <<< "$w") + y ))" click "$2" > /dev/null
}
new_folder() {
  local m
  m=$(mark)
  if [[ $1 == shortcut ]]; then
    keys mod control+shift tap 49 mod none
  elif [[ $1 == toolbar ]]; then
    point new-folder 272
  else
    point "$1" 273
    wait_log "$m" 'popup configured' || fail "no menu for $1"
    shot "menu-$2"
    keys tap 108 tap 28
  fi
  wait_log "$m" 'new folder sheet' || fail "New Folder did not open from $1"
  run "$ANDROMEDA" settle > /dev/null
}
mkdir -p "$DOCS/ab"
m=$(mark)
client folders open "$DOCS"
wait_log "$m" 'new folder access 0' || fail 'writable destination not detected'
wait_log "$m" 'geometry item ab ' || fail 'folder row did not appear'
shot folder-browser
new_folder toolbar
keys tap 45 tap 1
run "$ANDROMEDA" settle > /dev/null
[[ ! -e $DOCS/x ]] && mapped || fail 'Escape created a folder or cancelled Open'
new_folder view background
keys tap 30 tap 48
shot new-folder
m=$(mark); keys tap 28
wait_log "$m" 'new folder failed' || fail 'duplicate was not refused'
shot duplicate
[[ ! -e "$DOCS/ab (copy)" ]] && mapped || fail 'duplicate was auto-renamed or submitted'
m=$(mark); keys tap 46 tap 28
wait_log "$m" "location $DOCS/abc$" || fail 'retry lost draft or did not enter abc'
[[ -d $DOCS/abc ]] && mapped || fail 'Create answered Open'
action picker.cancel
[[ $(result folders) == CANCELLED* && -d $DOCS/abc ]] || fail 'Open cancellation removed created folder'
wait_for 'Open remained mapped' unmapped

m=$(mark)
client choose select_folder "$DOCS"
wait_log "$m" 'geometry item ab ' || fail 'Choose Folder did not list ab'
new_folder "item ab" inside
shot create-inside
m=$(mark); keys tap 45 tap 28
wait_log "$m" "location $DOCS/ab/x$" || fail 'New Folder Inside did not enter ab/x'
[[ -d $DOCS/ab/x && ! -e $DOCS/x ]] && mapped || fail 'wrong parent or unsolicited answer'
action picker.accept
[[ $(result choose) == "RESULT $DOCS/ab/x" ]] || fail 'Choose Folder returned a different directory'
wait_for 'Choose Folder remained mapped' unmapped

m=$(mark)
client destination save "$DOCS" original.txt
wait_log "$m" 'new folder access 0' || fail 'Save destination not writable'
new_folder shortcut
m=$(mark); keys tap 44 tap 28
wait_log "$m" "location $DOCS/z$" || fail 'shortcut did not navigate after creating z'
[[ -d $DOCS/z ]] && mapped || fail 'Create answered Save'
action picker.accept
[[ $(result destination) == "RESULT $DOCS/z/original.txt" ]] || fail 'Save lost filename or destination'
wait_for 'Save remained mapped' unmapped
echo 'PASS New Folder (toolbar, background retry, inside, shortcut, exact results, cancellation)'

client open open "$DOCS"
wait_for "the primary button does not read Open" grep -Fq "picker primary [Open]" "$OUT/picker.log"
# note.txt first: a count of 1 proves the listing is in, so the 0 for note.png comes from the filter.
select_names 1 "['note.txt']"
select_names 0 "['note.png']"
select_names 1 "['note.txt']"
# Space previews the selected file, as in Files; a second Space closes the preview.
before=$(wc -l < "$OUT/picker.log")
keys tap 57
wait_for "Space in the picker did not open Quick Look" eval "tail -n +$((before + 1)) \"$OUT/picker.log\" | grep -q \"quick look show .*note.txt\""
wait_for "Quick Look did not reach the previewer" grep -q "ShowFile file://.*note.txt" "$OUT/previewer.log"
keys tap 57
wait_for "a second Space did not close Quick Look" eval "tail -n +$((before + 1)) \"$OUT/picker.log\" | grep -q \"quick look close\""
action picker.accept
[[ $(result open) == "RESULT $DOCS/note.txt" ]] || fail "OpenFile returned: $(result open)"
wait_for "the picker window stayed open after Open" unmapped
echo "PASS open (txt filter hides note.png, Space previews)"

client save save "$DOCS" draft.txt
action picker.name "[<'report.txt'>]"
action picker.accept
[[ $(result save) == "RESULT $DOCS/report.txt" ]] || fail "SaveFile returned: $(result save)"
wait_for "the picker window stayed open after Save" unmapped
echo "PASS save"

client cancel open "$DOCS"
action picker.cancel
[[ $(result cancel) == CANCELLED* ]] || fail "Cancel returned: $(result cancel)"
wait_for "the picker window stayed open after Cancel" unmapped
echo "PASS cancel"

# Portal choices come back as chosen (a pop keeps its default, a check its value), and a Save with no folder from the
# caller starts where this app saved last.
# The impl accepts only the frontend: the helper takes its bus name once xdg-desktop-portal is gone.
kill "$PORTAL_PID"
wait "$PORTAL_PID" 2> /dev/null || true
impl() { # name, method, app id, [folder]
  local name=$1; shift
  run "${env_all[@]}" python3 "$ROOT/tests/e2e/filechooser_impl_call.py" "$@" > "$OUT/client-$name.log" 2>&1 &
  wait_for "the picker window did not map ($name)" mapped
  run "$ANDROMEDA" settle > /dev/null
}
impl choices1 SaveFile org.test.Editor "$DOCS"
action picker.name "[<'one.txt'>]"
action picker.accept
[[ $(result choices1) == "RESULT 0 file://$DOCS/one.txt quality=low,readonly=true" ]] \
  || fail "choices came back as: $(result choices1)"
wait_for "the picker window stayed open after the choices Save" unmapped
impl remembered SaveFile org.test.Editor
action picker.name "[<'two.txt'>]"
action picker.accept
[[ $(result remembered) == "RESULT 0 file://$DOCS/two.txt quality=low,readonly=true" ]] \
  || fail "a Save with no folder did not start in the app's last folder: $(result remembered)"
echo "PASS choices + last folder per app"
