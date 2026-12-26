#!/usr/bin/env python3
"""Checks who may ask this portal for a screen cast, on the private bus shell_cast.sh starts.

Usage: shell_cast_client.py <output> <chooser run log> [<window identifier> <command that closes the window>]
       shell_cast_client.py impostor
"""
import subprocess
import sys
import time

from gi.repository import Gio, GLib

DEST = "org.freedesktop.impl.portal.desktop.andromeda"
DESKTOP = "/org/freedesktop/portal/desktop"
IMPL = "org.freedesktop.impl.portal."
FRONTEND = "org.freedesktop.portal.Desktop"
SHELL = "org.andromeda.Shell1"

impostor = sys.argv[1:] == ["impostor"]
output, chooser_log = sys.argv[1:3] if not impostor else (None, None)
window, close_window = sys.argv[3:5] if len(sys.argv) > 4 else (None, None)
count = 0


class Denied(Exception):
    pass


class Peer:
    """One bus connection, with the name it owns or none."""

    def __init__(self, name=None):
        address = Gio.dbus_address_get_for_bus_sync(Gio.BusType.SESSION)
        flags = Gio.DBusConnectionFlags
        self.bus = Gio.DBusConnection.new_for_address_sync(
            address, flags.AUTHENTICATION_CLIENT | flags.MESSAGE_BUS_CONNECTION)
        if name:
            reply = self.bus.call_sync("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
                                       "RequestName", GLib.Variant("(su)", (name, 4)), None, 0, 5000, None)
            check(reply.unpack()[0] == 1, f"could not own {name}")

    def call(self, path, member, signature, *args):
        interface, method = member.rsplit(".", 1)
        try:
            return self.bus.call_sync(DEST, path, IMPL + interface, method, GLib.Variant(signature, args), None, 0,
                                      10000, None).unpack()
        except GLib.Error as error:
            if Gio.DBusError.get_remote_error(error) == "org.freedesktop.DBus.Error.AccessDenied":
                raise Denied from error
            raise

    def create(self, session):
        return self.call(DESKTOP, "ScreenCast.CreateSession", "(oosa{sv})", request(), session, "", {})[0]

    def select(self, session, source=None):
        options = {"types": GLib.Variant("u", 3), "cursor_mode": GLib.Variant("u", 2)}
        if source:
            entry = {key: GLib.Variant("s", value) for key, value in source.items()}
            options["restore_data"] = GLib.Variant("(suv)", ("andromeda", 2, GLib.Variant("aa{sv}", [entry])))
        return self.call(DESKTOP, "ScreenCast.SelectSources", "(oosa{sv})", request(), session, "", options)[0]

    def start(self, session):
        response, results = self.call(DESKTOP, "ScreenCast.Start", "(oossa{sv})", request(), session, "", "", {})
        return response, results.get("streams", [])

    def cast(self, source=None):
        path = new_session()
        check(self.create(path) == 0, "CreateSession failed")
        check(self.select(path, source) == 0, "SelectSources failed")
        return path, *self.start(path)

    def close(self, session):
        self.call(session, "Session.Close", "()")

    def open(self, session):
        """Whether the portal still serves the session."""
        try:
            self.bus.call_sync(DEST, session, "org.freedesktop.DBus.Properties", "Get",
                               GLib.Variant("(ss)", (IMPL + "Session", "version")), None, 0, 5000, None)
            return True
        except GLib.Error:
            return False


def check(condition, message):
    if not condition:
        sys.exit(f"FAIL: {message}")


def number():
    global count
    count += 1
    return count


def request():
    return f"{DESKTOP}/request/cast_test/r{number()}"


def new_session():
    return f"{DESKTOP}/session/cast_test/s{number()}"


def denied(message, call, *args):
    try:
        call(*args)
    except Denied:
        return
    sys.exit(f"FAIL: {message}")


def until(condition, message):
    for _ in range(100):
        if condition():
            return
        time.sleep(0.05)
    sys.exit(f"FAIL: {message}")


def chooser_runs():
    try:
        with open(chooser_log, encoding="utf-8") as log:
            return len(log.readlines())
    except FileNotFoundError:
        return 0


if impostor:
    # Another program that took the shell's name while the shell was gone.
    denied("a program with the shell's bus name created a cast session", Peer(SHELL).create, new_session())
    print("PASS: the shell's bus name alone opens nothing")
    sys.exit()

screen = {"kind": "monitor", "output": output}
stranger, frontend, shell = Peer(), Peer(FRONTEND), Peer(SHELL)

# A caller that is neither the frontend nor the shell gets nothing, also not on a session that exists.
denied("a stranger created a cast session", stranger.create, new_session())
path, response, streams = shell.cast(screen)
check(response == 0 and len(streams) == 1 and streams[0][0] > 0, f"the shell got {response} {streams} for its screen")
denied("a stranger selected sources on the shell's session", stranger.select, path, screen)
denied("a stranger started the shell's session", stranger.start, path)
denied("a stranger closed the shell's session", stranger.close, path)
check(shell.open(path), "the shell's session ended")

# The shell is let in for the screen cast alone.
denied("the shell took a screenshot through the portal", shell.call, DESKTOP, "Screenshot.Screenshot", "(ossa{sv})",
       request(), "", "", {})
denied("the shell picked a color through the portal", shell.call, DESKTOP, "Screenshot.PickColor", "(ossa{sv})",
       request(), "", "", {})
denied("the shell created a remote desktop session", shell.call, DESKTOP, "RemoteDesktop.CreateSession",
       "(oosa{sv})", request(), new_session(), "", {})
denied("the shell selected remote desktop devices", shell.call, DESKTOP, "RemoteDesktop.SelectDevices",
       "(oosa{sv})", request(), path, "", {})
denied("the shell started remote desktop on its cast session", shell.call, DESKTOP, "RemoteDesktop.Start",
       "(oossa{sv})", request(), path, "", "", {})
try:
    shell.call(DESKTOP, "RemoteDesktop.ConnectToEIS", "(osa{sv})", path, "", {})
    sys.exit("FAIL: the shell got input control through its cast session")
except GLib.Error:
    pass

# Neither side reaches the other's session.
check(frontend.create(path) != 0, "the frontend replaced the shell's session")
check(frontend.select(path, screen) != 0, "the frontend selected sources on the shell's session")
other, response, streams = frontend.cast()
check(response == 0 and len(streams) == 1, f"the frontend got {response} {streams}")
check(chooser_runs() == 1, f"the picker ran {chooser_runs()} times for an app")
denied("the shell closed an app's session", shell.close, other)
frontend.close(other)

shell.close(path)
until(lambda: not shell.open(path), "Close left the shell's session open")

# The shell never opens the picker: a source that is gone, or none at all, is an error.
for source in ({"kind": "monitor", "output": "NOWHERE-1"}, {"kind": "window", "identifier": "gone"}, None):
    path, response, streams = shell.cast(source)
    check(response == 2 and not streams, f"{source} gave the shell {response} {streams}")
    shell.close(path)

if window:
    path, response, streams = shell.cast({"kind": "window", "identifier": window})
    check(response == 0 and len(streams) == 1 and streams[0][1]["source_type"] == 2,
          f"the shell got {response} {streams} for a window")
    closed = []
    shell.bus.signal_subscribe(DEST, IMPL + "Session", "Closed", path, None, 0, lambda *_: closed.append(True))
    # The match rule is on the bus before the window goes.
    shell.bus.call_sync("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "GetId", None, None, 0,
                        5000, None)
    subprocess.run(close_window, shell=True, check=True)

    def saw_closed():
        while GLib.MainContext.default().iteration(False):
            pass
        return closed

    until(saw_closed, "the session did not close with its window")
check(chooser_runs() == 1, "the shell opened the picker")

# A shell that leaves the bus leaves no session behind.
path, response, _ = shell.cast(screen)
check(response == 0, "the last cast did not start")
shell.bus.close_sync(None)
until(lambda: not frontend.open(path), "the session outlived the shell")
print("PASS: the shell casts the source it names, everyone else goes through the frontend")
