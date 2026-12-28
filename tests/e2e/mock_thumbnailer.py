#!/usr/bin/env python3
"""A busy org.freedesktop.thumbnails.Thumbnailer1 on the session bus: it takes every request and finishes none."""
import dbus
import dbus.mainloop.glib
import dbus.service
from gi.repository import GLib

NAME = "org.freedesktop.thumbnails.Thumbnailer1"


class Thumbnailer(dbus.service.Object):
    handle = 0

    @dbus.service.method(NAME, in_signature="asasssu", out_signature="u")
    def Queue(self, uris, mime_types, flavor, scheduler, handle_to_dequeue):
        self.handle += 1
        print("queued", *uris, flush=True)
        return dbus.UInt32(self.handle)


dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
bus = dbus.SessionBus()
name = dbus.service.BusName(NAME, bus)
service = Thumbnailer(bus, "/org/freedesktop/thumbnails/Thumbnailer1")
print("ready", flush=True)
GLib.MainLoop().run()
