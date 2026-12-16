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
# Verify caller-only features on the same private bus (the app itself always uses its real DBus impl).
kill "$PORTAL_PID"
wait "$PORTAL_PID" 2>/dev/null || true
cat > "$RUNTIME/probe.py" <<'PY'
#!/usr/bin/env python3
"""Calls org.freedesktop.impl.portal.FileChooser on the Files picker directly, so a test can pass options GTK cannot
(choices, no current_folder). Usage: filechooser_impl_call.py SaveFile|OpenFile <app_id> [current_folder]
Prints "RESULT <response> <uris> <choices>" once the window answers."""
import sys

from gi.repository import Gio, GLib

method, app_id = sys.argv[1], sys.argv[2]
options = {
    "choices": GLib.Variant("a(ssa(ss)s)", [
        ("quality", "Quality", [("high", "High"), ("low", "Low")], "low"),
        ("readonly", "Open read-only", [], "true"),
    ]),
}
case, folder = sys.argv[3:5]
options["current_folder"] = GLib.Variant("ay", folder.encode() + b"\0")
if case == "many":
    options["multiple"] = GLib.Variant("b", True)
elif case == "folder":
    options["directory"] = GLib.Variant("b", True)
elif case == "savefiles":
    options["files"] = GLib.Variant("aay", [b"alpha.txt\0", b"second.txt\0"])
elif case == "changed":
    options.pop("current_folder")
    options["current_file"] = GLib.Variant("ay", (folder+"/Schedule.txt").encode() + b"\0")
elif case in ("long", "typed"):
    options["accept_label"] = GLib.Variant("s", "_Store a local copy in this destination")
    options["filters"] = GLib.Variant("a(sa(us))", [("Web Page, complete", [(0,"*.html")]), ("All files", [(0,"*")])])
    options["current_name"] = GLib.Variant("s", "Project notes and an exceptionally long title with characters and months.html")
bus = Gio.bus_get_sync(Gio.BusType.SESSION)
# The impl accepts only the frontend: on the private test bus this script is it.
owned = bus.call_sync("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "RequestName",
                      GLib.Variant("(su)", ("org.freedesktop.portal.Desktop", 3)), GLib.VariantType("(u)"),
                      Gio.DBusCallFlags.NONE, 5000, None).unpack()[0]
if owned != 1:
    sys.exit(f"could not own org.freedesktop.portal.Desktop ({owned})")
reply = bus.call_sync("org.freedesktop.impl.portal.desktop.andromeda.Files", "/org/freedesktop/portal/desktop",
                      "org.freedesktop.impl.portal.FileChooser", method,
                      GLib.Variant("(osssa{sv})", ("/org/test/request/1", app_id, "", "", options)),
                      GLib.VariantType("(ua{sv})"), Gio.DBusCallFlags.NONE, 120000, None)
response, results = reply.unpack()
uris = " ".join(results.get("uris", []))
choices = ",".join(f"{k}={v}" for k, v in results.get("choices", []))
print(f"RESULT {response} {uris} {choices}", flush=True)

PY
probe() {
  local case=$1 method=$2
  run "${env_all[@]}" python3 -I "$RUNTIME/probe.py" "$method" org.test.Layout "$case" "$DOCS" > "$OUT/client-$case.log" 2>&1 &
  wait_for "no window for $case" mapped
  run "$ANDROMEDA" settle >/dev/null
}
expect() {
  [[ $(result "$1") == "RESULT 0 $2 quality=low,readonly=true" ]] || fail "unexpected $1: $(cat "$OUT/client-$1.log")"
  wait_for "$1 stayed open" unmapped
}
probe long SaveFile
shot long
win > "$OUT/window-long.json"
python3 -I - "$OUT" "$PICKER_WIDTH" <<'CHECK'
import json, sys
from pathlib import Path
from PIL import Image
out = Path(sys.argv[1])
win = json.loads((out / "window-long.json").read_text())
assert win["w"] == int(sys.argv[2]), win
im = Image.open(out / "long.png").convert("RGB")
x, y, w, h = (win[key] for key in ("x","y","w","h"))
assert x >= 0 and y >= 0 and x+w <= im.width and y+h <= im.height, win
def accent(i,j):
    r,g,b = im.getpixel((i,j))
    return b-max(r,g)>72
pixels = [(i,j) for j in range(y+h-48,y+h) for i in range(x,x+w) if accent(i,j)]
assert pixels, "long action is not visible"
left, right = min(i for i,j in pixels),max(i for i,j in pixels)+1
top, bottom = min(j for i,j in pixels),max(j for i,j in pixels)+1
print("Long primary",left,top,right,bottom,"window",x,y,w,h,flush=True)
assert 8<=x+w-right<=24 and 8<=y+h-bottom<=24, "action cut at window edge"
assert right-left>=200 and bottom-top>=28, "clipped primary"
# The text in 'Save to docs' occupies the left edge of the metadata row.
start = x+(56 if w==480 else 200)+12
bg = im.getpixel((start-4,y+h-72))
ink = sum(max(rgb)-min(rgb) < 20 and max(abs(a-b) for a,b in zip(rgb,bg))>44
          for i in range(start+49,start+69) for j in range(y+h-81,y+h-61)
          for rgb in [im.getpixel((i,j))])
assert ink >= 25, ("missing destination basename",ink)
print("PASS long primary bounds and visible destination",w,ink)
CHECK
action picker.accept
expect long "file://$DOCS/Project%20notes%20and%20an%20exceptionally%20long%20title%20with%20characters%20and%20months.html"

probe typed SaveFile
keys tap 45
shot typed
keys tap 28
expect typed "file://$DOCS/x.html"
echo "PASS keyboard replaced only the long stem and kept both choices, extension and focus"
if [[ $PICKER_WIDTH == 800 && $scale == 1 && $scheme == dark ]]; then
  probe many OpenFile
  select_names 2 "['Receipts.txt','Schedule.txt']"
  shot many
  action picker.accept
  expect many "file://$DOCS/Receipts.txt file://$DOCS/Schedule.txt"
  probe folder OpenFile
  select_names 1 "['Archive']"
  shot folder
  action picker.accept
  expect folder "file://$DOCS/Archive"
  probe savefiles SaveFiles
  select_names 1 "['Nested']"
  shot savefiles
  action picker.accept
  expect savefiles "file://$DOCS/Nested/alpha.txt file://$DOCS/Nested/second.txt"
  probe changed SaveFile
  m=$(wc -l < "$LOG")
  action picker.accept
  wait_log "$m" 'picker primary .Replace.' || fail "current_file ignored"
  mv "$DOCS/Schedule.txt" "$DOCS/previous.txt"
  echo new > "$DOCS/Schedule.txt"
  action picker.accept
  run "$ANDROMEDA" settle > /dev/null
  mapped || fail "Replace applied to a changed entry"
  shot changed
  action picker.cancel
  wait_for "changed stayed open" unmapped
  echo "PASS OpenFile multiple, folder, SaveFiles and changed-target guard"
fi

