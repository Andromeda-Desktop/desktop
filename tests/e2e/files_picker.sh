#!/usr/bin/env bash
# Files P3: the FileChooser portal. A GTK 4 app (gtk_file_dialog.py, GDK_DEBUG=portals) opens Gtk.FileDialog;
# xdg-desktop-portal routes it to `andromeda-files --picker` (andromeda-files.portal). Fails when:
#   - the picker window does not map for OpenFile, or the app does not get back the chosen file,
#   - the details pane shows before a file is selected, or a selected file does not bring it,
#   - the "*.txt" filter shows note.png, or the picker does not let the app pick note.txt,
#   - SaveFile does not return <folder>/<typed name>, or Cancel does not end the dialog as cancelled,
#   - the sidebar does not show the folders open in Files, newest first, or a click on one does not go there,
#   - Space on note.txt does not send ShowFile to the previewer (a windowless mock), or a second Space does not toggle it.
# Writes the picker, portal and client logs to $OUT (default ./artifacts/files-picker).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/files-picker}
source "$(dirname "$0")/lib.sh"
FILES=${FILES:-$ROOT/apps/files/build/andromeda-files}
PORTAL=${PORTAL:-/usr/lib/xdg-desktop-portal}
# Set FILEOPS to the built daemon to include the separate New Folder replay. Stock picker smoke needs no daemon.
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
cleanup_picker() {
  if [[ -n ${paused_daemon:-} ]]; then
    kill -CONT "$paused_daemon" 2>/dev/null || true
  fi
  kill "$BUS_PID" 2>/dev/null || true
  kill $(jobs -p) 2>/dev/null || true
  wait 2>/dev/null
  rm_runtime
}
trap cleanup_picker EXIT
env_all=(env DBUS_SESSION_BUS_ADDRESS="$BUS" HOME="$HOME_DIR" XDG_CONFIG_HOME="$HOME_DIR/.config"
  XDG_DATA_HOME="$HOME_DIR/.local/share" XDG_STATE_HOME="$HOME_DIR/.local/state" XDG_CURRENT_DESKTOP=andromeda)

if [[ -n ${FILEOPS:-} ]]; then
  [[ -x $FILEOPS ]] || fail "missing FileOps executable: $FILEOPS"
  spawn "${env_all[@]}" "$FILEOPS" > "$OUT/fileops.log" 2>&1
  FILEOPS_PID=$!
fi

# A windowless previewer: Space in the picker reaches Quick Look, and focus stays in the picker.
DBUS_SESSION_BUS_ADDRESS="$BUS" python3 -I "$ROOT/tests/e2e/mock_previewer.py" "$OUT/previewer.log" > "$OUT/previewer.out" 2>&1 &
POINTER=$ROOT/compositor/build-debug/tests/pointer-client
keys() { run "$POINTER" 1280 720 keyboard-only "$@" > /dev/null; }

run "${env_all[@]}" ANDROMEDA_LOG_LEVEL=debug DESK_FILES_GEOMETRY=1 "$FILES" --picker > "$OUT/picker.log" 2>&1 &
spawn "${env_all[@]}" XDG_DESKTOP_PORTAL_DIR="$RUNTIME/portals" "$PORTAL" --verbose > "$OUT/portal.log" 2>&1
PORTAL_PID=$!

WAIT_S=5
on_bus() { DBUS_SESSION_BUS_ADDRESS=$BUS gdbus introspect --session -d "$1" -o "$2" > /dev/null 2>&1; }
if [[ -n ${FILEOPS:-} ]]; then
  wait_for "the daemon is not on the bus" on_bus org.andromeda.FileOps1 /org/andromeda/FileOps1
fi
wait_for "the picker is not on the bus" on_bus org.freedesktop.impl.portal.desktop.andromeda.Files /org/freedesktop/portal/desktop
wait_for "xdg-desktop-portal is not on the bus" on_bus org.freedesktop.portal.Desktop /org/freedesktop/portal/desktop

win() { run "$ANDROMEDA" windows --json | jq -c "[.. | objects | select(.app_id? == \"$PICKER\")][0] // empty"; }
mapped() { local w; w=$(win); [[ -n $w && $(jq .w <<< "$w") -gt 0 ]]; }
unmapped() { [[ -z $(win) ]]; }
action() { # name [gvariant parameter list]
  # A yes counts only once the window has had the focus for a moment (app/consent_pause.h). The pointer waits beside the
  # window: over a row it would bring a tooltip, whose slow frames without a GPU pull the next double click apart.
  if [[ $1 == picker.accept ]]; then
    run "$POINTER" 1280 720 move 1220 700 > /dev/null
    sleep 0.8
  fi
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

if [[ -n ${FILEOPS:-} ]]; then
  source "$ROOT/tests/e2e/files_picker_folders.inc"
fi

client open open "$DOCS"
wait_for "the primary button does not read Open" grep -Fq "picker primary [Open]" "$OUT/picker.log"
! grep -q "details pane on" "$OUT/picker.log" || fail "the details pane shows with nothing selected"
# note.txt first: a count of 1 proves the listing is in, so the 0 for note.png comes from the filter.
select_names 1 "['note.txt']"
wait_for "the selection did not bring the details pane" grep -q "details pane on mode docked" "$OUT/picker.log"
select_names 0 "['note.png']"
select_names 1 "['note.txt']"
# Space toggles Quick Look. The windowless previewer sees two ShowFile(toggle=true)
# requests for the same URI, not an explicit Close or a particular debug log.
preview_count() { [[ $(grep -Fxc "ShowFile file://$DOCS/note.txt True" "$OUT/previewer.log" 2>/dev/null || true) == "$1" ]]; }
keys tap 57
wait_for "Space did not request Quick Look" preview_count 1
keys tap 57
wait_for "a second Space did not toggle Quick Look" preview_count 2
action picker.accept
[[ $(result open) == "RESULT $DOCS/note.txt" ]] || fail "OpenFile returned: $(result open)"
wait_for "the picker window stayed open after Open" unmapped
echo "PASS open (txt filter hides note.png, Space previews)"

LOG=$OUT/picker.log
open_row() {
  local x y w
  w=$(win)
  read -r x y < <(grep -F "geometry item $1 " "$LOG" | tail -1 | awk '{print $(NF-1), $NF}')
  run "$POINTER" 1280 720 move "$(( $(jq .x <<< "$w") + x ))" "$(( $(jq .y <<< "$w") + y ))" \
    click 272 pause 80 click 272 > /dev/null
}

mkdir -p "$DOCS/Nested"
echo old > "$DOCS/Nested/old.txt"
before=$(wc -l < "$LOG")
client save save "$DOCS" draft.txt
wait_log "$before" 'geometry item Nested ' || fail "Save opened without a browser"
shot save-browser
keys tap 45 # typing x replaces the selected stem, not the extension
open_row Nested
wait_log "$before" "location $DOCS/Nested$" || fail "Save did not navigate into Nested"
wait_log "$before" 'geometry item old.txt ' || fail "the nested file was not listed"
shot save-nested
action picker.accept
[[ $(result save) == "RESULT $DOCS/Nested/x.txt" ]] || fail "SaveFile lost the destination or name: $(result save)"
[[ ! -e $DOCS/Nested/x.txt ]] || fail "the picker, not the caller, wrote x.txt"
wait_for "the picker window stayed open after Save" unmapped
echo "PASS Save navigates with the edited stem and does not write output"

echo other > "$DOCS/old.txt"
before=$(wc -l < "$LOG")
client replace save "$DOCS" draft.txt
wait_log "$before" 'geometry item old.txt ' || fail "Save did not show the existing file"
open_row old.txt
run "$ANDROMEDA" settle > /dev/null
mapped || fail "activating a file submitted the unrelated draft name"
action picker.accept
wait_log "$before" 'picker primary .Replace.' || fail "Save did not ask before replacing old.txt"
before=$(wc -l < "$LOG")
open_row Nested
wait_log "$before" "location $DOCS/Nested$" || fail "Replace blocked navigation"
wait_log "$before" 'picker primary .Save.' || fail "stale Replace carried over into Nested"
action picker.accept
wait_log "$before" 'picker primary .Replace.' || fail "new target did not require its own Replace"
shot save-replace
mapped || fail "Replace for the parent applied to the child"
action picker.accept
[[ $(result replace) == "RESULT $DOCS/Nested/old.txt" ]] || fail "wrong Replace URI: $(result replace)"
[[ $(cat "$DOCS/old.txt") == other && $(cat "$DOCS/Nested/old.txt") == old ]] || fail "picker wrote before caller"
wait_for "the picker window stayed open after Replace" unmapped
echo "PASS existing file activation and Replace limited to one destination"

# A pending click on Replace remains confirmation, not a shortcut to browse a newly substituted folder.
printf original > "$DOCS/retyped.txt"
before=$(wc -l < "$LOG")
client retyped save "$DOCS" retyped.txt
wait_log "$before" 'geometry item retyped.txt ' || fail "Save did not show the replacement fixture"
action picker.accept
wait_log "$before" 'picker primary .Replace.' || fail "Save did not ask before replacing retyped.txt"
mv "$DOCS/retyped.txt" "$DOCS/retyped-original.txt"
mkdir "$DOCS/retyped.txt"
printf keep > "$DOCS/retyped.txt/sentinel"
before=$(wc -l < "$LOG")
action picker.accept
wait_log "$before" 'picker primary .Save.' || fail "the changed target did not clear Replace"
run "$ANDROMEDA" settle > /dev/null
! log_since "$LOG" "$before" "location $DOCS/retyped.txt$" || fail "stale Replace navigated into the new directory"
mapped || fail "stale Replace accepted the new target"
! grep -q '^RESULT' "$OUT/client-retyped.log" || fail "stale Replace returned a result"
before=$(wc -l < "$LOG")
action picker.accept
wait_log "$before" "location $DOCS/retyped.txt$" || fail "fresh Save did not allow deliberate folder navigation"
mapped || fail "browsing submitted Save"
action picker.cancel
[[ $(result retyped) == CANCELLED* ]] || fail "retyped Save did not cancel"
[[ $(cat "$DOCS/retyped-original.txt") == original && $(cat "$DOCS/retyped.txt/sentinel") == keep ]] \
  || fail "Save altered the existing files"
wait_for "the changed-target picker stayed open after Cancel" unmapped
echo "PASS stale Replace rejects a new folder without writing or navigating; fresh Save can browse"

client escape save "$DOCS" draft.txt
keys tap 1
[[ $(result escape) == CANCELLED* ]] || fail "Escape did not cancel Save from the name input"
wait_for "the picker stayed open after Escape" unmapped

# "Open now": the folders of Files' windows and tabs, the one used last first, above Favourites; one click goes there.
WORK=$HOME_DIR/Work
mkdir -p "$WORK/Invoices" "$WORK/site/src" "$WORK/api/src" "$WORK/Posters"
FILES_LOG=$OUT/files.log
files_app() { spawn "${env_all[@]}" ANDROMEDA_LOG_LEVEL=debug "$FILES" "$@" > "$FILES_LOG" 2>&1; FILES_PID=$!; }
files_action() { # name, gvariant parameter list
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d dev.andromeda.Files -o /dev/andromeda/Files \
    -m org.freedesktop.Application.ActivateAction "$1" "@av ${2:-[]}" '@a{sv} {}' > /dev/null
}
files_windows() { [[ $(run "$ANDROMEDA" windows --json | jq '[.. | objects | select(.app_id? == "dev.andromeda.Files")] | length') == "$1" ]]; }
# The labels under "Open now" of the open picker, top first, as the picker logs them.
open_now() { grep "open now \[" "$LOG" | tail -n 1 | sed 's/.*open now \[\(.*\)\].*/\1/'; }
shows() { [[ $(open_now) == "$1" ]]; }
place_row() { grep -E "geometry place $1 [0-9]+ [0-9]+\$" "$LOG" | tail -n 1 | awk '{print $NF}'; }
# The folder of a locked vault is an ordinary empty one: a file saved there would not be in the vault.
VAULT=$HOME_DIR/Vaults/Private
mkdir -p "$VAULT" "$HOME_DIR/.local/share/andromeda/files"
printf '[{"name": "Private", "cipher": "%s", "mount": "%s"}]' "$HOME_DIR/cipher" "$VAULT" \
  > "$HOME_DIR/.local/share/andromeda/files/vaults.json"
files_app "$VAULT" "$WORK/Invoices" "$WORK/site/src"
wait_for "the three Files windows did not map" files_windows 3
files_action go "[<'$WORK/api/src'>]"
wait_for "Files did not go to the third folder" grep -q "location $WORK/api/src\$" "$FILES_LOG"
keys mod control tap 20 mod none # Ctrl+T: a tab
wait_for "no second tab" grep -q "tab new 2 of 2" "$FILES_LOG"
files_action go "[<'$WORK/site/src'>]"
wait_for "the tab did not go to its folder" grep -q "location $WORK/site/src\$" "$FILES_LOG"
before=$(wc -l < "$LOG")
client opennow save "$DOCS" poster.txt
wait_for "Open now is not the folders of Files, newest first: $(open_now)" shows "src (site), src (api), Invoices"
wait_log "$before" "geometry place Invoices " || fail "no row for Invoices"
(($(place_row Invoices) < $(place_row home))) || fail "Open now is not above Favourites"
shot save-open-now
# The window follows Files while it is open.
files_action go "[<'$WORK/Posters'>]"
wait_for "Open now did not follow Files: $(open_now)" shows "Posters, src, Invoices"
wait_log "$before" "geometry place Posters " || fail "no row for Posters"
run "$ANDROMEDA" settle > /dev/null
w=$(win)
read -r x y < <(grep "geometry place Posters " "$LOG" | tail -n 1 | awk '{print $(NF-1), $NF}')
before=$(wc -l < "$LOG")
run "$POINTER" 1280 720 move "$(($(jq .x <<< "$w") + x))" "$(($(jq .y <<< "$w") + y))" click 272 > /dev/null
wait_log "$before" "location $WORK/Posters\$" || fail "one click on Posters did not go there"
action picker.accept
[[ $(result opennow) == "RESULT $WORK/Posters/poster.txt" ]] || fail "Save after Open now returned: $(result opennow)"
wait_for "the picker window stayed open after Open now" unmapped
kill "$FILES_PID"
wait "$FILES_PID" 2> /dev/null || true
wait_for "the picker did not notice that Files is gone" bash -c "tail -n +$((before + 1)) '$LOG' | grep -q 'open now: 0 folders'"
before=$(wc -l < "$LOG")
client closed save "$DOCS" poster.txt
wait_log "$before" "open now \\[\\]" || fail "Open now shows folders with Files closed: $(open_now)"
action picker.cancel
[[ $(result closed) == CANCELLED* ]] || fail "Cancel returned: $(result closed)"
wait_for "the picker window stayed open after Cancel" unmapped
! DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d org.freedesktop.DBus -o /org/freedesktop/DBus \
  -m org.freedesktop.DBus.NameHasOwner dev.andromeda.Files | grep -q true || fail "the picker started Files"
echo "PASS Open now shows the folders of Files and follows them"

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
