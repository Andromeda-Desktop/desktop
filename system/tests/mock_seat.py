#!/usr/bin/env python3
# logind's seat0 and greetd's control socket on a test system bus, for people_bus.sh. argv: the state file, the log and
# the socket. The state file holds one JSON object that the test rewrites, read at each call:
#   {"front": "c1", "sessions": {"c1": {"uid": 1000, "user": "asha", "type": "wayland", "locked": false, "locks": true}}}
# The caller (this uid) owns the session named by "mine". A session with "locks" sets its LockedHint 0.2 s (or
# "lock_ms") after LockSession; without, never. test.Seat.Front(s) brings a session to the front, as Ctrl+Alt+F-key does;
# SetType(ss) is what logind says when a compositor takes a session over.
# greetd's `person <uid>` and `greeter` do the same, except while the state has "greetd": "<error>".
import json
import os
import socket
import sys
import threading

import dbus
import dbus.mainloop.glib
import dbus.service
from gi.repository import GLib

ROOT = "/org/freedesktop/login1"
MANAGER = "org.freedesktop.login1.Manager"
PROPS = "org.freedesktop.DBus.Properties"
STATE, LOG, SOCKET = sys.argv[1:4]


def load():
    with open(STATE) as state:
        return json.load(state)


def store(state):
    with open(STATE + ".new", "w") as out:
        json.dump(state, out)
    os.rename(STATE + ".new", STATE)


def record(line):
    with open(LOG, "a") as log:
        log.write(line + "\n")


def path_of(sid):
    return dbus.ObjectPath(f"{ROOT}/session/{sid}" if sid else "/")


class Seat(dbus.service.FallbackObject):
    def __init__(self, bus):
        super().__init__(bus, ROOT)

    @dbus.service.method(MANAGER, out_signature="a(susso)")
    def ListSessions(self):
        return [(sid, dbus.UInt32(s["uid"]), s["user"], "seat0", path_of(sid)) for sid, s in load()["sessions"].items()]

    @dbus.service.method(MANAGER, in_signature="u", out_signature="o")
    def GetSessionByPID(self, pid):
        return path_of(load()["mine"])

    @dbus.service.method(MANAGER, in_signature="u", out_signature="o")
    def GetUser(self, uid):
        return dbus.ObjectPath(f"{ROOT}/user/_{uid}")

    @dbus.service.method(MANAGER, in_signature="s")
    def LockSession(self, sid):
        record(f"LockSession {sid}")
        if load()["sessions"][str(sid)].get("locks", True):
            GLib.timeout_add(load()["sessions"][str(sid)].get("lock_ms", 200), self.locked, str(sid))

    def locked(self, sid):
        state = load()
        state["sessions"][sid]["locked"] = True
        store(state)
        record(f"locked {sid}")
        return False

    @dbus.service.method("test.Seat", in_signature="s")
    def Front(self, sid):
        state = load()
        state["front"] = str(sid)
        store(state)
        self.PropertiesChanged("org.freedesktop.login1.Seat", {"ActiveSession": dbus.Struct((sid, path_of(sid)))}, [],
                               path="/seat/seat0")

    @dbus.service.method("test.Seat", in_signature="ss")
    def SetType(self, sid, kind):
        state = load()
        state["sessions"][str(sid)]["type"] = str(kind)
        store(state)
        self.PropertiesChanged("org.freedesktop.login1.Session", {"Type": kind}, [], path=f"/session/{sid}")

    @dbus.service.signal(PROPS, signature="sa{sv}as", rel_path_keyword="path")
    def PropertiesChanged(self, interface, changed, invalidated, path=None):
        pass

    @dbus.service.method(PROPS, in_signature="s", out_signature="a{sv}")
    def GetAll(self, interface):
        return {"PreparingForSleep": False}

    @dbus.service.method(PROPS, in_signature="ss", out_signature="v", rel_path_keyword="path")
    def Get(self, interface, name, path=None):
        state = load()
        if path.startswith("/user/"):
            return dbus.Struct((state["mine"], path_of(state["mine"])))
        if path.startswith("/seat/"):
            return dbus.Struct((state["front"], path_of(state["front"])))
        if not path.startswith("/session/"):
            return {"PreparingForSleep": dbus.Boolean(False), "InhibitDelayMaxUSec": dbus.UInt64(1_500_000)}[name]
        session = state["sessions"][path.rsplit("/", 1)[-1]]
        return {"Class": session.get("class", "user"), "Type": session.get("type", "wayland"),
                "State": session.get("state", "online"), "LockedHint": dbus.Boolean(session.get("locked", False))}[name]


def greetd(seat):
    server = socket.socket(socket.AF_UNIX)
    server.bind(SOCKET)
    server.listen()
    while True:
        conn, _ = server.accept()
        line = conn.makefile().readline().strip()
        state = load()
        open_ones = ",".join(sid for sid, s in state["sessions"].items() if not s.get("locked") and s.get("type") != "tty")
        record(f"greetd {line} open={open_ones}")
        if state.get("greetd"):
            conn.sendall(f"error {state['greetd']}\n".encode())
        else:
            conn.sendall(b"ok\n")
            words = line.split()
            to = "g1" if words[0] == "greeter" else next(sid for sid, s in state["sessions"].items() if s["uid"] == int(words[1]))
            if to == "g1":
                state["sessions"]["g1"] = {"uid": 999, "user": "greeter", "class": "greeter", "type": "tty"}
                store(state)
            GLib.idle_add(lambda: seat.Front(to) and False)
        conn.close()


dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
bus = dbus.bus.BusConnection(os.environ["DBUS_SYSTEM_BUS_ADDRESS"])
name = dbus.service.BusName("org.freedesktop.login1", bus)
threading.Thread(target=greetd, args=(Seat(bus),), daemon=True).start()
print("ready", flush=True)
GLib.MainLoop().run()
