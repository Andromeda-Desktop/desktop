#!/usr/bin/env bash
# Trial only: pictures of the Editor's find bar and line tools and of the Viewer, in light and dark.
set -uo pipefail
OUT=${OUT:-$(pwd)/artifacts/apps-shots}
source "$(dirname "$0")/lib.sh"
boot_headless 1
mkdir -p "$RUNTIME/files/shop/src"
cat > "$RUNTIME/files/shop/src/basket.ts" <<'TS'
import { store } from "./store"
import { formatPrice } from "./format"

// Adds up the basket, with today's offers taken off
export function basketTotal(basket: Basket): Total {
  let total = 0
  let saved = 0

  for (const item of basket.items) {
    const offer = store.offerFor(item)
    const price = item.price * item.count

    if (offer) {
      saved += price * offer.part
    }
    total += price
  }

  return { total: total - saved, saved, text: formatPrice(total) }
}
TS
python3 -I - "$RUNTIME/files/Trail guide.pdf" <<'PY'
import cairo, sys
s = cairo.PDFSurface(sys.argv[1], 595, 842)
c = cairo.Context(s)
for n in range(1, 7):
    c.set_font_size(30); c.move_to(72, 120); c.show_text(f"{n}  Over the pass")
    c.set_font_size(14)
    for i in range(30):
        c.move_to(72, 170 + i * 20); c.show_text("The trail leaves the road at the stone arch and drops to the river.")
    c.show_page()
s.finish()
PY
cat > "$RUNTIME/settings.py" <<'PY'
import sys, dbus, dbus.service, dbus.mainloop.glib
from gi.repository import GLib
I = "org.freedesktop.portal.Settings"
VALUES = {"org.freedesktop.appearance": {"color-scheme": dbus.UInt32(int(sys.argv[1]), variant_level=1)}}
class S(dbus.service.Object):
    @dbus.service.method(I, in_signature="as", out_signature="a{sa{sv}}")
    def ReadAll(self, namespaces): return VALUES
    @dbus.service.method(I, in_signature="ss", out_signature="v")
    def ReadOne(self, namespace, key):
        if key not in VALUES.get(namespace, {}): raise dbus.exceptions.DBusException("none", name="org.freedesktop.portal.Error.NotFound")
        return VALUES[namespace][key]
    @dbus.service.method(I, in_signature="ss", out_signature="v")
    def Read(self, namespace, key): return dbus.UInt32(int(self.ReadOne(namespace, key)), variant_level=2)
    @dbus.service.method("org.freedesktop.DBus.Properties", in_signature="ss", out_signature="v")
    def Get(self, interface, name): return dbus.UInt32(2, variant_level=1)
dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
bus = dbus.SessionBus(); name = dbus.service.BusName("org.freedesktop.portal.Desktop", bus); s = S(bus, "/org/freedesktop/portal/desktop")
print("ready", flush=True); GLib.MainLoop().run()
PY
for look in light:2 dark:1; do
  t=${look%:*}
  bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
  BUS=$(sed -n 1p <<< "$bus_info"); BUS_PID=$(sed -n 2p <<< "$bus_info")
  DBUS_SESSION_BUS_ADDRESS=$BUS python3 "$RUNTIME/settings.py" "${look#*:}" > "$OUT/settings-$t.log" 2>&1 &
  settings=$!
  sleep 1
  act() { # app path action
    DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$1" -o "$2" -m org.freedesktop.Application.ActivateAction "$3" '[]' '{}' > /dev/null
  }
  E="dev.andromeda.TextEditor /dev/andromeda/TextEditor"; V="dev.andromeda.Viewer /dev/andromeda/Viewer"
  run env DBUS_SESSION_BUS_ADDRESS="$BUS" ANDROMEDA_LOG_LEVEL=debug "$ROOT/apps/editor/build/andromeda-editor" "$RUNTIME/files/shop/src/basket.ts" > "$OUT/editor-$t.log" 2>&1 &
  app=$!
  sleep 4; run grim "$OUT/editor-1-open-$t.png"
  act $E edit.find; sleep 0.7
  run wtype total; sleep 1; run grim "$OUT/editor-2-find-$t.png"
  run wtype -k Return; run wtype -k Return; sleep 1; run grim "$OUT/editor-3-next-$t.png"
  run wtype -k Escape; sleep 0.5
  run wtype -M ctrl -k Home -m ctrl; run wtype -k Down -k Down -k Down -k Down -k Down; run wtype -M shift -k Down -k Down -k Down -m shift; sleep 0.3
  run wtype -k Tab; sleep 0.5; run grim "$OUT/editor-4-indented-$t.png"
  act $E edit.comment; sleep 0.5; run grim "$OUT/editor-5-commented-$t.png"
  act $E edit.duplicate; sleep 0.5; run grim "$OUT/editor-6-duplicated-$t.png"
  kill "$app" 2> /dev/null; pkill -f andromeda-editor; sleep 0.5
  run env DBUS_SESSION_BUS_ADDRESS="$BUS" ANDROMEDA_PREVIEW_HELPER="$ROOT/apps/viewer/build/subprojects/andromeda-preview/andromeda-preview-helper" ANDROMEDA_LOG_LEVEL=debug \
    "$ROOT/apps/viewer/build/andromeda-viewer" "$RUNTIME/files/Trail guide.pdf" > "$OUT/viewer-$t.log" 2>&1 &
  sleep 4; run grim "$OUT/viewer-1-open-$t.png"
  act $V view.page-view; sleep 0.8; run grim "$OUT/viewer-3-page-view-$t.png"; run wtype -k Escape; sleep 0.4
  act $V view.two-pages; sleep 1; run grim "$OUT/viewer-4-two-pages-$t.png"
  act $V view.page-view; sleep 0.8; run grim "$OUT/viewer-5-page-view-two-$t.png"; run wtype -k Escape; sleep 0.4
  act $V view.dark-paper; sleep 1; run grim "$OUT/viewer-6-dark-paper-$t.png"
  act $V view.dark-paper; act $V view.two-pages; sleep 0.6
  act $V file.print; sleep 1; run grim "$OUT/viewer-2-no-print-window-$t.png"
  pkill -f andromeda-viewer; kill "$settings" "$BUS_PID"; sleep 0.5
done
ls "$OUT"/*.png
