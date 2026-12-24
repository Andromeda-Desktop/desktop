#!/usr/bin/env python3
"""Owns org.freedesktop.portal.Desktop on the bus in DBUS_SESSION_BUS_ADDRESS with only the Print interface. Writes each
document it is asked to print to argv[1]/print-<n>.pdf, and appends "Print <parent window> <title>" to argv[1]/print.log."""
import os
import sys

import dbus
import dbus.mainloop.glib
import dbus.service
from gi.repository import GLib


class Printing(dbus.service.Object):
    def __init__(self, bus, out):
        super().__init__(bus, "/org/freedesktop/portal/desktop")
        self.out = out
        self.count = 0

    @dbus.service.method("org.freedesktop.portal.Print", in_signature="ssha{sv}", out_signature="o")
    def Print(self, parent, title, document, options):
        self.count += 1
        fd = document.take()
        with open(f"{self.out}/print-{self.count}.pdf", "wb") as copy:
            copy.write(os.pread(fd, os.fstat(fd).st_size, 0))
        os.close(fd)
        with open(f"{self.out}/print.log", "a") as log:
            log.write(f"Print {parent or '-'} {title}\n")
        return f"/org/freedesktop/portal/desktop/request/1_1/{options['handle_token']}"


dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
bus = dbus.SessionBus()
name = dbus.service.BusName("org.freedesktop.portal.Desktop", bus)
printing = Printing(bus, sys.argv[1])
print("ready", flush=True)
GLib.MainLoop().run()
