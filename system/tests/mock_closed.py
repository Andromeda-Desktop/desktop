#!/usr/bin/env python3
"""systemd-oomd (system bus) and the compositor's Apps.App (session bus) for closed_bus.sh.
dsk.test.Closed.Kill(s unit) on the system bus emits what oomd emits after it ended the unit of an app.
argv: the session bus, then a file with a line `<unit> <app id or -> <runs 0|1> <windows> <windowless ms>` per app."""
import sys

import dbus
import dbus.mainloop.glib
import dbus.service
from gi.repository import GLib

OOMD = "org.freedesktop.oom1"
COMPOSITOR = "org.andromeda.Compositor1"
APPS = "/user.slice/user-1000.slice/user@1000.service/app.slice/"


class Oomd(dbus.service.Object):
    @dbus.service.signal("org.freedesktop.oom1.Manager", signature="ss")
    def Killed(self, cgroup, reason):
        pass

    @dbus.service.method("dsk.test.Closed", in_signature="s")
    def Kill(self, unit):
        self.Killed(APPS + unit, "memory-pressure")


class Apps(dbus.service.Object):
    @dbus.service.method("org.andromeda.Compositor1.Apps", in_signature="s", out_signature="sbuu")
    def App(self, unit):
        with open(sys.argv[2]) as table:
            for line in table:
                name, app, runs, windows, windowless = line.split()
                if name == unit:
                    return ("" if app == "-" else app, runs == "1", int(windows), int(windowless))
        return ("", False, 0, 0)


dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
system = dbus.SystemBus()
session = dbus.bus.BusConnection(sys.argv[1])
names = (dbus.service.BusName(OOMD, system), dbus.service.BusName(COMPOSITOR, session))
objects = (Oomd(system, "/org/freedesktop/oom1"), Apps(session, "/org/andromeda/Compositor1/Apps"))
print("ready", flush=True)
GLib.MainLoop().run()
