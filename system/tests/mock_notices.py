#!/usr/bin/env python3
"""org.freedesktop.Notifications for store_bus.py: writes every call into the file argv[1], one JSON list a line, and
presses "keep" on the notice whose number stands in the file argv[2]. Prints "ready"."""
import json
import sys
from pathlib import Path

from gi.repository import Gio, GLib

CALLS, PRESS = Path(sys.argv[1]), Path(sys.argv[2])
NAME, PATH = "org.freedesktop.Notifications", "/org/freedesktop/Notifications"
XML = f"""<node><interface name="{NAME}"><method name="Notify"><arg type="s" direction="in"/><arg type="u" direction="in"/>
<arg type="s" direction="in"/><arg type="s" direction="in"/><arg type="s" direction="in"/><arg type="as" direction="in"/>
<arg type="a{{sv}}" direction="in"/><arg type="i" direction="in"/><arg type="u" direction="out"/></method>
<method name="CloseNotification"><arg type="u" direction="in"/></method></interface></node>"""
bus = Gio.bus_get_sync(Gio.BusType.SESSION)
shown = 0


def on_call(_bus, _sender, _path, _iface, method, params, call):
    global shown
    if method == "Notify":
        shown += 1
        _, _, _, summary, body, actions, _, _ = params.unpack()
        row, answer = ["Notify", shown, summary, body, actions], GLib.Variant("(u)", (shown,))
    else:
        row, answer = ["Close", params.unpack()[0]], None
    with CALLS.open("a") as calls:
        calls.write(json.dumps(row) + "\n")
    call.return_value(answer)


def press():
    if PRESS.exists() and (number := PRESS.read_text()):
        PRESS.unlink()
        bus.emit_signal(None, PATH, NAME, "ActionInvoked", GLib.Variant("(us)", (int(number), "keep")))
    return True


bus.register_object(PATH, Gio.DBusNodeInfo.new_for_xml(XML).interfaces[0], on_call, None, None)
Gio.bus_own_name_on_connection(bus, NAME, Gio.BusNameOwnerFlags.NONE, lambda *_: print("ready", flush=True), None)
GLib.timeout_add(50, press)
GLib.MainLoop().run()
