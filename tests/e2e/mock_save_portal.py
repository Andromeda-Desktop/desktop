#!/usr/bin/env python3
"""Owns org.freedesktop.portal.Desktop on the bus in DBUS_SESSION_BUS_ADDRESS with only the FileChooser. SaveFile picks
argv[1]/<the name it was offered> and prints "SaveFile <name>"; OpenFile picks
the files argv[2:], or the folder argv[1] when it is asked for one."""
import sys

import dbus
import dbus.mainloop.glib
import dbus.service
from gi.repository import GLib


class Chooser(dbus.service.Object):
    @dbus.service.method("org.freedesktop.portal.FileChooser", in_signature="ssa{sv}", out_signature="o", sender_keyword="sender")
    def SaveFile(self, parent, title, options, sender=None):
        name = str(options["current_name"])
        print("SaveFile", name, flush=True)
        return self.pick([f"{sys.argv[1]}/{name}"], options, sender)

    @dbus.service.method("org.freedesktop.portal.FileChooser", in_signature="ssa{sv}", out_signature="o", sender_keyword="sender")
    def OpenFile(self, parent, title, options, sender=None):
        return self.pick([sys.argv[1]] if options.get("directory") else sys.argv[2:], options, sender)

    def pick(self, files, options, sender):
        path = f"/org/freedesktop/portal/desktop/request/{sender[1:].replace('.', '_')}/{options['handle_token']}"
        uris = dbus.Array([GLib.filename_to_uri(file, None) for file in files], signature="s")
        request = Request(self.connection, path)
        GLib.timeout_add(50, lambda: request.Response(0, dbus.Dictionary({"uris": uris}, signature="sv")))
        return path


class Request(dbus.service.Object):
    @dbus.service.signal("org.freedesktop.portal.Request", signature="ua{sv}")
    def Response(self, response, results):
        pass


dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
bus = dbus.SessionBus()
name = dbus.service.BusName("org.freedesktop.portal.Desktop", bus)
chooser = Chooser(bus, "/org/freedesktop/portal/desktop")
print("ready", flush=True)
GLib.MainLoop().run()
