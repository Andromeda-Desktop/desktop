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

# Sourced by files_picker.sh with FILEOPS set. Uses only the private session and its disposable home.
LOG=$OUT/picker.log
mark() { wc -l < "$LOG"; }
point() {
  local x y w
  w=$(win)
  read -r x y < <(grep -E "geometry $1 " "$LOG" | tail -1 | awk '{print $(NF-1), $NF}')
  # "view" is eight pixels above the page bottom. A decorated window's
  # content inset can otherwise put that click on the breadcrumb boundary.
  if [[ $1 == view ]]; then
    y=$((y - 64))
  fi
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
    keys tap 102 tap 28 # Home selects New Folder regardless of pointer hover
  fi
  wait_log "$m" 'new folder sheet 0' || fail "New Folder did not open from $1"
  run "$ANDROMEDA" settle > /dev/null
}
mkdir -p "$DOCS/ab"
m=$(mark)
case "$PROBE" in
open)
m=$(mark)
client folders open "$DOCS"
wait_log "$m" 'new folder access 0' || fail 'writable destination not detected'
wait_log "$m" 'geometry item ab ' || fail 'folder row did not appear'
shot folder-browser
new_folder toolbar
keys tap 45 tap 1
shot cancelled-sheet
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
;;
choose)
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
;;
save)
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
;;
stale)
m=$(mark)
mkdir "$DOCS/locked"
chmod 0555 "$DOCS/locked"
m=$(mark)
client locked open "$DOCS/locked"
wait_log "$m" 'new folder access 13' || fail 'permission denial not surfaced'
shot read-only
chmod 0755 "$DOCS/locked"
m=$(mark); keys mod control tap 19 mod none
wait_log "$m" 'new folder access 0' || fail 'Reload did not recheck permission'
new_folder shortcut
mv "$DOCS/locked" "$DOCS/former"
mkdir "$DOCS/locked"
m=$(mark); keys tap 45 tap 28
wait_log "$m" 'new folder failed' || fail 'same-path replacement did not fail closed'
[[ ! -e $DOCS/locked/x && ! -e $DOCS/former/x ]] && mapped || fail 'created in stale or substituted directory'
shot replaced
m=$(mark); keys tap 1
wait_log "$m" 'new folder access 0' || fail 'reopening did not refresh parent'
new_folder shortcut
m=$(mark); keys tap 21 tap 28
wait_log "$m" "location $DOCS/locked/y$" || fail 'fresh confirmation could not use replacement'
action picker.cancel
[[ $(result locked) == CANCELLED* ]] || fail 'stale destination test lost request'
wait_for 'locked picker remained mapped' unmapped
echo 'PASS read-only reload, stale parent rejection and fresh confirmation'
;;
delayed)
m=$(mark)
# Pause only this private daemon. An operation confirmed before switching destinations
# can finish, but it cannot change the current folder or send a response on its own.
m=$(mark)
client delayed select_folder "$DOCS"
wait_log "$m" 'new folder access 0' || fail 'missing destination for delayed job'
new_folder shortcut
paused_daemon=$FILEOPS_PID
kill -STOP "$FILEOPS_PID"
m=$(mark); keys tap 48 tap 28
wait_log "$m" 'new folder submitted' || fail 'missing delayed request'
action go "[<'file://$DOCS/ab'>]"
wait_log "$m" "location $DOCS/ab$" || fail 'navigation did not detach sheet'
kill -CONT "$FILEOPS_PID"
unset paused_daemon
wait_for 'confirmed job never ran' test -d "$DOCS/b"
run "$ANDROMEDA" settle > /dev/null
action picker.accept
[[ $(result delayed) == "RESULT $DOCS/ab" ]] || fail 'late settlement changed user destination'
wait_for 'delayed picker remained mapped' unmapped
echo 'PASS detached operation did not hijack folder selection'
;;
legacy)
m=$(mark)
# An older service only knows NewFolder. That operation would automatically
# number collisions; do not issue it even if the new method is missing.
kill "$FILEOPS_PID"
wait "$FILEOPS_PID" 2>/dev/null || true
DBUS_SESSION_BUS_ADDRESS="$BUS" python3 -I - > "$OUT/old-daemon.log" 2>&1 <<'PYTHON' &
import dbus
import dbus.mainloop.glib
import dbus.service
from gi.repository import GLib

class OldManager(dbus.service.Object):
    @dbus.service.method("org.andromeda.FileOps1", in_signature="ays", out_signature="o")
    def NewFolder(self, directory, name):
        print("unexpected fallback", flush=True)
        return "/unexpected"

dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
bus = dbus.SessionBus()
name = dbus.service.BusName("org.andromeda.FileOps1", bus)
manager = OldManager(bus, "/org/andromeda/FileOps1")
print("ready", flush=True)
GLib.MainLoop().run()
PYTHON
wait_for "old daemon is not ready" grep -q '^ready' "$OUT/old-daemon.log"
m=$(mark)
client legacy open "$DOCS"
wait_log "$m" 'new folder access 0' || fail 'missing directory for old service test'
new_folder shortcut
m=$(mark); keys tap 45 tap 28
wait_log "$m" 'new folder failed' || fail 'missing method was not reported'
shot unsupported
[[ ! -e $DOCS/x ]] && mapped || fail 'old service created a folder or submitted'
! grep -q 'unexpected fallback' "$OUT/old-daemon.log" || fail 'called NewFolder on old service'
keys tap 1
action picker.cancel
[[ $(result legacy) == CANCELLED* ]] || fail 'old service prevented cancellation'
wait_for 'legacy picker remained mapped' unmapped
echo 'PASS missing exact method fails without downgrade'
;;
esac
exit 0
