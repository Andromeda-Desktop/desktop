#!/usr/bin/env python3
# org.andromeda.System1 People on the bus DBUS_SYSTEM_BUS_ADDRESS names. MOCK_PEOPLE lists the other people as
# "login:Name[+]" separated by commas, the + for somebody who is logged in; MOCK_WANTED is what TakeWanted answers once.
# Each Switch is a line "Switch <login>" in the file of the first argument; it answers as the service does.
# Ring is a line "Ring <alarm>" there too, and test.People Ringing(us) emits a timer of that uid and name.
# List prints "List", so a script knows that the shell follows the service.
# test.People: Leave(u) emits Leaving(u), Come(u) puts a uid at the screen, Want(s) sets the next TakeWanted.
import os
import sys

import dbus
import dbus.mainloop.glib
import dbus.service
from gi.repository import GLib

PEOPLE = "org.andromeda.System1.People"


class People(dbus.service.Object):
    calls = sys.argv[1] if len(sys.argv) > 1 else os.devnull
    wanted = os.environ.get("MOCK_WANTED", "")
    at_screen = os.getuid()
    others = [p.rstrip("+").split(":") + [p.endswith("+")] for p in os.environ.get("MOCK_PEOPLE", "").split(",") if p]

    @dbus.service.signal(PEOPLE, signature="u")
    def Leaving(self, uid):
        pass

    @dbus.service.signal(PEOPLE, signature="usb")
    def Rang(self, uid, name, alarm):
        pass

    @dbus.service.signal("org.freedesktop.DBus.Properties", signature="sa{sv}as")
    def PropertiesChanged(self, interface, changed, invalidated):
        pass

    @dbus.service.method("org.freedesktop.DBus.Properties", in_signature="ss", out_signature="v")
    def Get(self, interface, name):
        return dbus.UInt32(self.at_screen)

    @dbus.service.method(PEOPLE, out_signature="b")
    def CanSwitch(self):
        return bool(self.others)

    @dbus.service.method(PEOPLE, out_signature="a(ussbt)")
    def List(self):
        print("List", flush=True)
        # Numbers no real account of a test computer has: the shell ignores its own user's, and GitHub's runner is 1001.
        rows = [(4001 + i, login, name, on, 0) for i, (login, name, on) in enumerate(self.others)]
        return dbus.Array(rows, signature="(ussbt)")

    @dbus.service.method(PEOPLE, in_signature="s", out_signature="s")
    def Switch(self, user):
        with open(self.calls, "a", encoding="utf-8") as calls:
            print("Switch", user, file=calls)
        return "session" if any(login == user and on for login, _, on in self.others) else "login"

    @dbus.service.method(PEOPLE, out_signature="s")
    def TakeWanted(self):
        wanted, self.wanted = self.wanted, ""
        return wanted

    @dbus.service.method("test.People", in_signature="u")
    def Leave(self, uid):
        self.Leaving(uid)

    @dbus.service.method(PEOPLE, in_signature="b")
    def Ring(self, alarm):
        with open(self.calls, "a", encoding="utf-8") as calls:
            print("Ring", "alarm" if alarm else "timer", file=calls)

    @dbus.service.method("test.People", in_signature="us")
    def Ringing(self, uid, name):
        self.Rang(uid, name, False)

    @dbus.service.method("test.People", in_signature="s")
    def Want(self, user):
        self.wanted = str(user)

    @dbus.service.method("test.People", in_signature="u")
    def Come(self, uid):
        self.at_screen = int(uid)
        self.PropertiesChanged(PEOPLE, {"AtScreen": dbus.UInt32(uid)}, [])


# AuthorizePower and Power each add a line with the action to the same file; MOCK_AUTH=no refuses the first.
class Login(dbus.service.Object):
    LOGIN = "org.andromeda.System1.Login"

    def record(self, line):
        with open(People.calls, "a", encoding="utf-8") as calls:
            print(line, file=calls)

    @dbus.service.method(LOGIN, in_signature="sb")
    def AuthorizePower(self, action, interactive):
        self.record(f"AuthorizePower {action}")
        if os.environ.get("MOCK_AUTH") == "no":
            raise dbus.DBusException("dismissed", name="org.freedesktop.DBus.Error.AccessDenied")

    @dbus.service.method(LOGIN, in_signature="s", out_signature="s")
    def CanPower(self, action):
        return "yes"

    @dbus.service.method(LOGIN, in_signature="sbb")
    def Power(self, action, interactive, skip_inhibitors):
        self.record(f"Power {action}")


dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
bus = dbus.bus.BusConnection(os.environ["DBUS_SYSTEM_BUS_ADDRESS"])
name = dbus.service.BusName("org.andromeda.System1", bus)
people = People(bus, "/org/andromeda/System1/People")
login = Login(bus, "/org/andromeda/System1/Login")
GLib.MainLoop().run()
