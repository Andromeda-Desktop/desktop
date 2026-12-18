#!/usr/bin/env python3
"""An org.freedesktop.Application on the replay's private session bus."""
import sys
from pathlib import Path

import dbus
import dbus.service
from dbus.mainloop.glib import DBusGMainLoop
from gi.repository import GLib

name, directory, slow = sys.argv[1:]
directory = Path(directory)
interface = "org.freedesktop.Application"


class App(dbus.service.Object):
    @staticmethod
    def activated(method, data):
        # A received token comes from the real Shell path, not from this fixture.
        assert data.get("activation-token") == data.get("desktop-startup-id")
        with (directory / "launches").open("a") as stream:
            stream.write(f"{name} {method}\n")

    @dbus.service.method(interface, in_signature="a{sv}", out_signature="", async_callbacks=("done", "failed"))
    def Activate(self, data, done, failed):
        self.activated("Activate", data)
        if slow == "true":
            GLib.timeout_add_seconds(7, done)
        else:
            done()

    @dbus.service.method(interface, in_signature="sava{sv}", out_signature="")
    def ActivateAction(self, action, params, data):
        assert not params
        self.activated(f"ActivateAction {action}", data)


DBusGMainLoop(set_as_default=True)
ownership = dbus.service.BusName(name, bus=dbus.SessionBus(), do_not_queue=True)
app = App(ownership, "/" + name.replace(".", "/").replace("-", "_"))
with (directory / "providers").open("a") as stream:
    stream.write(f"{name}\n")
GLib.MainLoop().run()
