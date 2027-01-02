#!/usr/bin/env python3
"""Opens the Mark-up window as the shell does: one picture over the session bus. Runs until the window closes."""
import fcntl
import os

from gi.repository import Gio, GLib

WIDTH, HEIGHT = 2880, 1800
SEALS = fcntl.F_SEAL_SEAL | fcntl.F_SEAL_SHRINK | fcntl.F_SEAL_GROW | fcntl.F_SEAL_WRITE

bus = Gio.bus_get_sync(Gio.BusType.SESSION)
bus.call_sync("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "RequestName",
              GLib.Variant("(su)", ("org.andromeda.Shell1", 0)), None, 0, -1)
picture = os.memfd_create("picture", os.MFD_CLOEXEC | os.MFD_ALLOW_SEALING)
row = b"".join(bytes((x * 255 // WIDTH, 96, 160, 255)) for x in range(WIDTH))
with os.fdopen(os.dup(picture), "wb") as out:
    out.writelines(row for _ in range(HEIGHT))
fcntl.fcntl(picture, fcntl.F_ADD_SEALS, SEALS)
handles = Gio.UnixFDList()
handle = handles.append(picture)
bus.call_with_unix_fd_list_sync("dev.andromeda.Markup", "/dev/andromeda/Markup", "dev.andromeda.Markup1", "Edit",
                                GLib.Variant("(huua{sv})", (handle, WIDTH, HEIGHT, {})), None, 0, GLib.MAXINT, handles)
