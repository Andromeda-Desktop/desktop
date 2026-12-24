#!/usr/bin/env python3
"""org.andromeda.UpdateHelper1.Apps for store_bus.py: an install puts "<package> 9.1-1" into the file argv[1], a removal
takes it out. The next word in the file argv[2] is the error it answers with instead. Prints "ready"."""
import sys
from pathlib import Path

from gi.repository import Gio, GLib

HERE, ERROR = Path(sys.argv[1]), Path(sys.argv[2])
NAME, PATH = "org.andromeda.UpdateHelper1", "/org/andromeda/UpdateHelper1/Apps"
XML = f"""<node><interface name="{NAME}.Apps">
<method name="Install"><arg type="s" direction="in"/></method><method name="Remove"><arg type="s" direction="in"/></method>
</interface></node>"""
bus = Gio.bus_get_sync(Gio.BusType.SESSION)


def on_call(_bus, sender, _path, _iface, method, params, call):
    if ERROR.exists():
        error = ERROR.read_text()
        ERROR.unlink()
        call.return_dbus_error(*error.split("|"))
        return
    for done in (0, 50, 100):
        bus.emit_signal(None, PATH, f"{NAME}.Apps", "Progress", GLib.Variant("(stt)", (params.unpack()[0], done, 100)))

    def finish():
        HERE.write_text("paint 9.1-1\n" if method == "Install" else "")
        call.return_value(None)
        return False

    GLib.timeout_add(300, finish)


bus.register_object(PATH, Gio.DBusNodeInfo.new_for_xml(XML).interfaces[0], on_call, None, None)
Gio.bus_own_name_on_connection(bus, NAME, Gio.BusNameOwnerFlags.NONE, lambda *_: print("ready", flush=True), None)
GLib.MainLoop().run()
