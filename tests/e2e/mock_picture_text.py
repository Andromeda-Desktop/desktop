#!/usr/bin/env python3
"""Owns org.andromeda.PictureText1 on the bus in DBUS_SESSION_BUS_ADDRESS and finds the same two words at the top of every
picture: "Rent" from a tenth to a fifth of its width and "भाडा" beside it."""
import os

import dbus
import dbus.mainloop.glib
import dbus.service
from gi.repository import GLib

NAME = "org.andromeda.PictureText1"


class Reader(dbus.service.Object):
    def __init__(self, bus):
        super().__init__(bus, "/org/andromeda/PictureText1")
        self.last = 0

    @dbus.service.method(NAME, in_signature="huuusas", out_signature="u")
    def Read(self, pixels, width, height, stride, form, scripts):
        fd = pixels.take()
        size = os.fstat(fd).st_size
        os.close(fd)
        assert size >= stride * height, (size, stride, height)
        self.last += 1
        GLib.timeout_add(50, self.say, self.last, int(width), int(height))
        return dbus.UInt32(self.last)

    def say(self, read, width, height):
        def quad(x0, x1):
            y0, y1 = height // 10, height // 10 + height // 40
            return dbus.Struct([dbus.Int32(v) for v in (x0, y0, x1, y0, x1, y1, x0, y1)], signature="iiiiiiii")

        def u(value):
            return dbus.UInt32(value)

        first, second = quad(width // 10, width // 5), quad(width // 4, width * 7 // 20)
        whole = quad(width // 10, width * 7 // 20)
        self.Found(u(read), dbus.Array([dbus.Struct([u(0), u(0), whole], signature="uu(iiiiiiii)")], signature="(uu(iiiiiiii))"))
        text = "Rent भाडा"
        words = [dbus.Struct([u(0), u(4), first], signature="uu(iiiiiiii)"), dbus.Struct([u(5), u(len(text.encode())), second], signature="uu(iiiiiiii)")]
        line = dbus.Struct([u(0), text, 0.9, dbus.Array(words, signature="(uu(iiiiiiii))")], signature="usda(uu(iiiiiiii))")
        self.Lines(u(read), dbus.Array([line], signature="(usda(uu(iiiiiiii)))"))
        self.Ended(u(read), "done", dbus.Array([], signature="s"))
        return False

    @dbus.service.method(NAME, in_signature="uiiuu")
    def Focus(self, read, x, y, width, height):
        pass

    @dbus.service.method(NAME, in_signature="u")
    def Stop(self, read):
        pass

    @dbus.service.method(NAME, out_signature="a(ssssstst)")
    def Models(self):
        return dbus.Array([], signature="(ssssstst)")

    @dbus.service.signal(NAME, signature="ua(uu(iiiiiiii))")
    def Found(self, read, lines):
        pass

    @dbus.service.signal(NAME, signature="ua(usda(uu(iiiiiiii)))")
    def Lines(self, read, lines):
        pass

    @dbus.service.signal(NAME, signature="usas")
    def Ended(self, read, reason, missing):
        pass


dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
bus = dbus.SessionBus()
name = dbus.service.BusName(NAME, bus)
reader = Reader(bus)
print("ready", flush=True)
GLib.MainLoop().run()
