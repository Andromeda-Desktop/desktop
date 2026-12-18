#!/usr/bin/env python3
"""Owns org.gnome.NautilusPreviewer on the bus in DBUS_SESSION_BUS_ADDRESS, with no window, so focus stays in the
caller. Speaks the shipped previewer's dev.andromeda.Preview1 and the legacy NautilusPreviewer2, and appends
"ShowFile <uri> <toggle>" and "Close" to argv[1] for either."""
import sys

import dbus
import dbus.mainloop.glib
import dbus.service
from gi.repository import GLib

IFACE = "org.gnome.NautilusPreviewer2"
PREVIEW = "dev.andromeda.Preview1"


class Previewer(dbus.service.Object):
    def __init__(self, bus, log):
        super().__init__(bus, "/org/gnome/NautilusPreviewer")
        self.log = log

    def record(self, line):
        with open(self.log, "a") as out:
            out.write(line + "\n")

    @dbus.service.method(IFACE, in_signature="ssb")
    def ShowFile(self, uri, parent_handle, toggle):
        self.record(f"ShowFile {uri} {bool(toggle)}")

    @dbus.service.method(IFACE)
    def Close(self):
        self.record("Close")

    @dbus.service.method(PREVIEW, in_signature="ssbuuttt")
    def ShowFileFor(self, uri, parent_handle, toggle, index, total, requester, serial, previous):
        self.record(f"ShowFile {uri} {bool(toggle)}")

    @dbus.service.method(PREVIEW, in_signature="tt")
    def CloseFor(self, requester, serial):
        self.record("Close")


dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
bus = dbus.SessionBus()
name = dbus.service.BusName("org.gnome.NautilusPreviewer", bus)
previewer = Previewer(bus, sys.argv[1])
print("ready", flush=True)
GLib.MainLoop().run()
