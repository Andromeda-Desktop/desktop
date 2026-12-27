#!/usr/bin/env python3
"""Stands in for xdg-desktop-portal for one call: owns org.freedesktop.portal.Desktop, calls an impl method and
prints the reply as JSON. Takes the name over from a stand-in that has not left the bus yet.
Usage: portal_frontend_call.py <dest> <interface.Method> [<GVariant tuple text> [<object path>]]
With --stdin it stays one frontend for many calls: each line holds the same arguments, separated by tabs, and gets one
line of reply; the end of the input is the frontend leaving the bus."""
import json
import sys

from gi.repository import Gio, GLib


def call(dest, member, text=None, path=None):
    interface, method = member.rsplit(".", 1)
    args = GLib.Variant.parse(None, text, None, None) if text else None
    reply = bus.call_sync(dest, path or "/org/freedesktop/portal/desktop", interface, method, args, None,
                          Gio.DBusCallFlags.NONE, 10000, None)
    print(json.dumps(reply.unpack()), flush=True)


bus = Gio.bus_get_sync(Gio.BusType.SESSION)
owned = bus.call_sync("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "RequestName",
                      GLib.Variant("(su)", ("org.freedesktop.portal.Desktop", 3)), GLib.VariantType("(u)"),
                      Gio.DBusCallFlags.NONE, 5000, None).unpack()[0]
if owned != 1:
    sys.exit(f"could not own org.freedesktop.portal.Desktop ({owned})")
if sys.argv[1:] == ["--stdin"]:
    for line in sys.stdin:
        call(*line.rstrip("\n").split("\t"))
else:
    call(*sys.argv[1:])
