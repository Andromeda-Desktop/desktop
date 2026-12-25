#!/usr/bin/env python3
# org.andromeda.System1 People on the bus DBUS_SYSTEM_BUS_ADDRESS names: test.People Leave(u) emits Leaving(u), as the
# service does when somebody else comes to the screen.
import os

import dbus
import dbus.mainloop.glib
import dbus.service
from gi.repository import GLib


class People(dbus.service.Object):
    @dbus.service.signal("org.andromeda.System1.People", signature="u")
    def Leaving(self, uid):
        pass

    @dbus.service.method("test.People", in_signature="u")
    def Leave(self, uid):
        self.Leaving(uid)


dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
bus = dbus.bus.BusConnection(os.environ["DBUS_SYSTEM_BUS_ADDRESS"])
name = dbus.service.BusName("org.andromeda.System1", bus)
people = People(bus, "/org/andromeda/System1/People")
GLib.MainLoop().run()
