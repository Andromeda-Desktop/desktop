#!/usr/bin/env python3
"""org.andromeda.Store1 on the test's own bus, with a small catalogue and no Flathub. An install stops at 62 % until the
file DIR/go appears, then puts the app's desktop file into DIR/applications. Calls go to DIR/calls, one a line.

Usage: store_stub.py DIR [ICONS]    ICONS: a folder with <app id>.png or .svg
"""
import sys
from pathlib import Path

import dbus
import dbus.service
from dbus.mainloop.glib import DBusGMainLoop
from gi.repository import GLib

NAME = "org.andromeda.Store1"
PROPERTIES = "org.freedesktop.DBus.Properties"
folder = Path(sys.argv[1])
icons = Path(sys.argv[2]) if len(sys.argv) > 2 else None
# id: name, summary, maker, verified, MB, what it may touch
APPS = {
    "org.kde.krita": ("Krita", "Paint and draw", "Krita Foundation", True, 142, ["files:host", "network"]),
    "org.gimp.GIMP": ("GIMP", "Edit photos", "The GIMP team", True, 118, ["files:host"]),
    "org.darktable.Darktable": ("darktable", "Develop raw photos", "The darktable team", False, 96, ["files:xdg-pictures"]),
}
INSTEAD = {"photoshop": ("Photoshop", ["org.gimp.GIMP", "org.kde.krita", "org.darktable.Darktable"])}


class Store(dbus.service.Object):
    jobs = []

    def note(self, line):
        with (folder / "calls").open("a") as calls:
            calls.write(line + "\n")

    def show(self):
        self.PropertiesChanged(NAME, {"Jobs": self.rows()}, [])

    def rows(self):
        rows = [dbus.Struct((dbus.UInt32(n), "install", app, state, dbus.UInt64(done), dbus.UInt64(total), "", ""),
                            signature="usssttss") for n, app, state, done, total in self.jobs]
        return dbus.Array(rows, signature="(usssttss)", variant_level=1)

    @dbus.service.signal(PROPERTIES, signature="sa{sv}as")
    def PropertiesChanged(self, interface, changed, invalidated):
        pass

    @dbus.service.method(PROPERTIES, in_signature="ss", out_signature="v")
    def Get(self, interface, name):
        return self.rows()

    @dbus.service.method(NAME, in_signature="su", out_signature="aa{sv}")
    def Search(self, query, limit):
        query = query.strip().lower()
        program, ids = INSTEAD.get(query, ("", []))
        if query and not ids:
            ids = [i for i, a in APPS.items() if a[0].lower().startswith(query)]
        found = []
        for app in ids[:limit]:
            name, summary, maker, verified, _, _ = APPS[app]
            icon = next((str(f) for f in icons.glob(app + ".*")), "") if icons else ""
            row = {"id": app, "name": name, "summary": summary, "developer": maker, "verified": verified, "icon": icon}
            found.append(dbus.Dictionary(row | ({"instead-of": program} if program else {}), signature="sv"))
        return dbus.Array(found, signature="a{sv}")

    @dbus.service.method(NAME, in_signature="s", out_signature="tttas")
    def Offer(self, app):
        return dbus.UInt64(APPS[app][4] * 1000 * 1000), dbus.UInt64(0), dbus.Array(APPS[app][5], signature="s")

    @dbus.service.method(NAME, in_signature="s", out_signature="u")
    def Install(self, app):
        self.note(f"Install {app}")
        total = APPS[app][4] * 1000 * 1000
        job = [len(self.jobs) + 1, app, "running", 0, total]
        self.jobs.append(job)
        self.show()

        def step():
            if job[2] != "running":
                return False
            stop = total if (folder / "go").exists() else total * 62 // 100
            job[3] = min(job[3] + total // 20, max(stop, job[3]))
            if job[3] == total:
                name = APPS[app][0]
                (folder / "applications").mkdir(exist_ok=True)
                (folder / "applications" / f"{app}.desktop").write_text(
                    f"[Desktop Entry]\nType=Application\nName={name}\nExec=sh -c 'echo {app} >> {folder}/started'\n")
                job[2] = "done"
            self.show()
            return True

        GLib.timeout_add(50, step)
        return dbus.UInt32(job[0])

    @dbus.service.method(NAME, in_signature="u", out_signature="")
    def Cancel(self, number):
        self.note(f"Cancel {number}")
        self.jobs[number - 1][2] = "cancelled"
        self.show()


DBusGMainLoop(set_as_default=True)
ownership = dbus.service.BusName(NAME, bus=dbus.SessionBus(), do_not_queue=True)
store = Store(ownership, "/org/andromeda/Store1")
GLib.MainLoop().run()
