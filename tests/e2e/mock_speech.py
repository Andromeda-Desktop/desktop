#!/usr/bin/env python3
"""Mock org.andromeda.Speech1: one voice and one language here, one voice to download. Calls are appended to argv[1].

A Speak says "Reading" is on its first sentence and goes on until it is stopped.
"""
import sys

import dbus
import dbus.mainloop.glib
import dbus.service
from gi.repository import GLib

NAME = "org.andromeda.Speech1"


def log(text):
    with open(sys.argv[1], "a") as f:
        f.write(text + "\n")


class Speech(dbus.service.Object):
    def __init__(self, bus):
        super().__init__(bus, "/org/andromeda/Speech1")
        self.last = 0

    @dbus.service.method(NAME, out_signature="a(sssssstst)")
    def Models(self):
        log("Models")
        size = dbus.UInt64(97_000_000)
        none = dbus.UInt64(0)
        return [
            ("emma", "voice", "en", "English (US)", "CC BY 4.0", "Somebody", size, "ready", none),
            ("jan", "voice", "de", "German", "CC BY 4.0", "Somebody", size, "absent", none),
            ("listen", "listen", "en de", "English and German", "CC BY 4.0", "Somebody", size, "ready", none),
        ]

    @dbus.service.method(NAME, in_signature="ssd", out_signature="u")
    def Speak(self, text, voice, rate):
        self.last += 1
        log(f"Speak {text}")
        end = len(text.split(".")[0].encode()) + 1
        GLib.timeout_add(100, lambda: self.Sentence(self.last, 0, end))
        return self.last

    @dbus.service.method(NAME, in_signature="u")
    def Pause(self, _id):
        log("Pause")

    @dbus.service.method(NAME, in_signature="u")
    def Resume(self, _id):
        log("Resume")

    @dbus.service.method(NAME, in_signature="ui")
    def Skip(self, _id, sentences):
        log(f"Skip {sentences}")

    @dbus.service.method(NAME, in_signature="u")
    def Stop(self, speak):
        log("Stop")
        GLib.idle_add(lambda: self.Ended(speak, "stopped"))

    @dbus.service.signal(NAME, signature="uuu")
    def Sentence(self, _id, _start, _end):
        pass

    @dbus.service.signal(NAME, signature="us")
    def Ended(self, _id, _reason):
        pass


dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
session = dbus.SessionBus()
Speech(session)
owned = dbus.service.BusName(NAME, session)
GLib.MainLoop().run()
