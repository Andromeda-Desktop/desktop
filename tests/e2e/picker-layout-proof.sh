#!/usr/bin/env bash
# Disposable CI-only layout/Return checks, normal Files + GTK + xdg-desktop-portal.
set -euo pipefail
if [[ $# == 0 ]]; then
  status=0
  for width in 800 760 480; do
    for theme in dark light; do
      for scale in 1 1.5 2; do
        OUT="$OUT/$width-$theme-$scale" PICKER_WIDTH=$width bash "$0" "$scale" "$theme" || status=1
      done
    done
  done
  exit "$status"
fi
scale=$1
scheme=$2
source "$(dirname "$0")/lib.sh"
FILES=${FILES:-$ROOT/apps/files/build/andromeda-files}
PORTAL=${PORTAL:-/usr/lib/xdg-desktop-portal}
CLIENT=$ROOT/tests/e2e/gtk_file_dialog.py
PICKER=dev.andromeda.Files.Picker
HOME_DIR=$RUNTIME/home
DOCS=$HOME_DIR/docs
boot_headless 1
mkdir -p "$HOME_DIR/.config"
case "$scale" in
  1) resolution=1280x720;;
  1.5) resolution=1920x1080;;
  2) resolution=2560x1440;;
esac
if [[ $scale != 1 ]]; then
  printf '\n[output.HEADLESS-1]\nmode = "%s@60"\nscale = %s\n' "$resolution" "$scale" >> "$RUNTIME/andromeda.toml"
  run "$ANDROMEDA" msg config-reload >/dev/null
fi
at_scale() { run "$ANDROMEDA" outputs --json > "$OUT/output.json"; jq -e ".[0].scale == $scale" "$OUT/output.json" >/dev/null; }
poll_for 5 at_scale || { cat "$OUT/output.json"; exit 1; }
mkdir -p "$HOME_DIR/Desktop" "$HOME_DIR/Downloads" "$HOME_DIR/Documents" "$HOME_DIR/Pictures"
cat > "$HOME_DIR/.config/user-dirs.dirs" <<'DIRS'
XDG_DESKTOP_DIR="$HOME/Desktop"
XDG_DOWNLOAD_DIR="$HOME/Downloads"
XDG_DOCUMENTS_DIR="$HOME/Documents"
XDG_PICTURES_DIR="$HOME/Pictures"
DIRS
mkdir -p "$DOCS/Archive" "$DOCS/December" "$DOCS/Nested" "$DOCS/Stories"
for name in Schedule Report Receipts; do printf 'Example' > "$DOCS/$name.txt"; done

fail() { echo "FAIL: $*"; exit 1; }
mkdir -p "$DOCS" "$RUNTIME/portals" "$HOME_DIR/.config/xdg-desktop-portal"
if [[ $PICKER_WIDTH != default ]]; then
  state="$HOME_DIR/.local/state/andromeda/$PICKER"
  mkdir -p "$state"
  printf '{"window":{"picker":{"width":%s,"height":520}}}\n' "$PICKER_WIDTH" > "$state/state.json"
fi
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

DBUS_SESSION_BUS_ADDRESS="$BUS" python3 -I - "$scheme" > "$OUT/theme.log" 2>&1 <<'THEME' &
import dbus, dbus.service, dbus.mainloop.glib, sys
from gi.repository import GLib
dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
bus = dbus.SessionBus()
name = dbus.service.BusName("org.freedesktop.impl.portal.desktop.andromeda.shell", bus)
class Settings(dbus.service.Object):
    @dbus.service.method("org.freedesktop.impl.portal.Settings", in_signature="ss", out_signature="v")
    def Read(self, ns, key):
        print(ns, key, flush=True)
        if key != "theme":
            raise dbus.DBusException("no key", name="org.freedesktop.portal.Error.NotFound")
        return dbus.Dictionary({"instance":dbus.UInt64(42), "generation":dbus.UInt64(1),
            "org.freedesktop.appearance":dbus.Dictionary({"color-scheme":dbus.UInt32(2 if sys.argv[1]=="light" else 1)}, signature="sv"),
            "org.andromeda.appearance":dbus.Dictionary({"corner-radius-scale":dbus.Double(1.25 if sys.argv[1]=="light" else 1)}, signature="sv")}, signature="sv")
settings = Settings(bus, "/org/freedesktop/portal/desktop")
print("ready", flush=True)
GLib.MainLoop().run()
THEME
poll_for 5 grep -q ready "$OUT/theme.log" || { cat "$OUT/theme.log"; exit 1; }
run "${env_all[@]}" ANDROMEDA_LOG_LEVEL=debug DESK_FILES_GEOMETRY=1 "$FILES" --picker > "$OUT/picker.log" 2>&1 &
spawn "${env_all[@]}" XDG_DESKTOP_PORTAL_DIR="$RUNTIME/portals" "$PORTAL" --verbose > "$OUT/portal.log" 2>&1
PORTAL_PID=$!

WAIT_S=5
on_bus() { DBUS_SESSION_BUS_ADDRESS=$BUS gdbus introspect --session -d "$1" -o "$2" > /dev/null 2>&1; }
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

LOG="$OUT/picker.log"
client save save "$DOCS" draft.txt
wait_log 0 'geometry item Nested ' || { tail -50 "$LOG"; exit 1; }
win > "$OUT/window-save.json"
shot save
keys tap 45 # type x to replace the stem
shot edited
keys tap 28 # keyboard submission, not picker.accept
[[ $(result save) == "RESULT $DOCS/x.txt" ]] || fail "Return: $(cat "$OUT/client-save.log")"
wait_for "the picker stayed open" unmapped
client replace save "$DOCS" Schedule.txt
keys tap 28
wait_log 0 'picker primary .Replace.' || fail "Return must not approve Replace"
shot replace
keys tap 1
[[ $(result replace) == CANCELLED* ]] || fail "Escape failed or Return also approved replacement"
wait_for "the picker stayed open" unmapped
grep -F 'org.andromeda.appearance theme' "$OUT/theme.log" || fail "the private appearance provider was not read"
echo PASS "$PICKER_WIDTH" "$scheme" "$scale"

