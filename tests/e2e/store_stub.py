#!/usr/bin/env python3
"""org.andromeda.Store1 on the test's own bus, with a small catalogue and no Flathub. An install stops at 62 % until the
file DIR/go appears, then puts the app's desktop file into DIR/applications. Calls that change something go to DIR/calls,
one a line; with a file DIR/stays a removal fails. Icons and screenshots are drawn here unless a folder has them. With a
file DIR/updates some installed apps have newer versions, or the ones it names: one of them wants more, one fails, and two
were updated lately.
With DIR/many there are more apps on the computer, and with DIR/undo-seconds a removal waits that long, not as long as
the store asks. DIR/places holds the distribution's name: its packages have every app but VLC, and snaps are set up,
which have GIMP, Krita and VLC. An install from there waits for the "password", the file DIR/password.
DIR/files.json has the downloaded files by their name, each with the answer of LookInside; a .deb waits for the password,
and an Android app tells no bytes and waits for DIR/go.
DIR/opinions holds the answer about ratings and download counts, and with DIR/silent both services are away.

Usage: store_stub.py DIR [ICONS [SHOTS]]    ICONS: <app id>.png or .svg; SHOTS: <app id>.jpg
"""
import json
import sys
import time
from pathlib import Path

import dbus
import dbus.service
from dbus.mainloop.glib import DBusGMainLoop
from gi.repository import GLib

NAME = "org.andromeda.Store1"
PROPERTIES = "org.freedesktop.DBus.Properties"
folder = Path(sys.argv[1])
icons = Path(sys.argv[2]) if len(sys.argv) > 2 else None
shots = Path(sys.argv[3]) if len(sys.argv) > 3 else None
DAY = 86_400
PLACES = ("create", "work", "talk", "play", "learn", "build", "tools")
# id: name, summary, maker, verified, MB, what it may touch, place, days since its last release
APPS = {
    "org.kde.krita": ("Krita", "Paint and draw", "Krita Foundation", True, 142, ["files:host", "network"], "create", 12),
    "org.gimp.GIMP": ("GIMP", "Edit photos", "The GIMP team", True, 118, ["files:host", "sockets:pulseaudio"], "create", 9),
    "org.darktable.Darktable": ("darktable", "Develop raw photos", "The darktable team", False, 96, ["files:xdg-pictures"],
                                "create", 21),
    "org.kde.digikam": ("digiKam", "Sort and tag a big photo library", "KDE", True, 204,
                        ["files:xdg-pictures", "files:xdg-videos", "network", "devices:all"], "create", 34),
    "org.mypaint.MyPaint": ("MyPaint", "Sketch with a tablet", "The MyPaint team", False, 41, ["files:home"], "create", 800),
    "org.inkscape.Inkscape": ("Inkscape", "Draw logos and icons", "Inkscape", True, 122, ["files:host"], "create", 60),
    "org.kde.kdenlive": ("Kdenlive", "Cut and mix videos", "KDE", True, 190, ["files:host", "network", "sockets:pulseaudio"], "create", 16),
    "org.shotcut.Shotcut": ("Shotcut", "Cut videos", "Meltytech", True, 160, ["files:host"], "create", 26),
    "org.openshot.OpenShot": ("OpenShot", "Cut simple videos", "OpenShot Studios", False, 210, ["files:host"], "create", 120),
    "io.lmms.LMMS": ("LMMS", "Make beats and songs", "The LMMS team", False, 88, ["files:home"], "create", 400),
    "org.musescore.MuseScore": ("MuseScore", "Write sheet music", "MuseScore", True, 134, ["files:xdg-documents"], "create", 5),
    "org.hydrogenmusic.Hydrogen": ("Hydrogen", "Program drums", "The Hydrogen team", False, 30, ["files:home"], "create", 90),
    "org.blender.Blender": ("Blender", "Model, animate and render in 3D", "Blender Foundation", True, 310, ["files:host"],
                            "create", 3),
    "org.freecad.FreeCAD": ("FreeCAD", "Design parts", "The FreeCAD team", True, 420, ["files:home"], "create", 44),
    "io.github.guillaumechereau.Goxel": ("Goxel", "Build in blocks", "Guillaume Chereau", False, 9, [], "create", 70),
    "net.scribus.Scribus": ("Scribus", "Lay out pages for print", "The Scribus team", False, 96, ["files:host"], "create", 130),
    "org.audacityteam.Audacity": ("Audacity", "Record and cut sound", "Muse Group", True, 34, ["files:host", "network", "sockets:pulseaudio"],
                                  "create", 18),
    "com.obsproject.Studio": ("OBS Studio", "Record the screen and stream", "OBS Project", True, 150,
                              ["files:host", "network", "devices:all", "sockets:pulseaudio"], "create", 2),
    "org.libreoffice.LibreOffice": ("LibreOffice", "Write, count and present", "The Document Foundation", True, 390,
                                    ["files:host", "network"], "work", 7),
    "org.gottcode.FocusWriter": ("FocusWriter", "Write without distraction", "Graeme Gott", False, 14, ["files:home"], "work", 55),
    "com.github.xournalpp.xournalpp": ("Xournal++", "Write on a PDF by hand", "The Xournal++ team", True, 38, ["files:host"],
                                       "work", 40),
    "org.kde.okular": ("Okular", "Read, mark and sign PDFs", "KDE", True, 60, ["files:host:ro"], "work", 16),
    "com.github.jeromerobert.pdfarranger": ("PDF Arranger", "Join and sort PDF pages", "Jérôme Robert", True, 12, [],
                                            "work", 6),
    "org.gnucash.GnuCash": ("GnuCash", "Keep the books", "The GnuCash team", True, 80, ["files:home", "network"], "work", 20),
    "org.mozilla.Thunderbird": ("Thunderbird", "Mail, calendar and contacts", "Thunderbird", True, 98,
                                ["files:xdg-download", "network", "talk:org.freedesktop.secrets"], "talk", 4),
    "org.kde.neochat": ("NeoChat", "Talk in groups over Matrix", "KDE", True, 24, ["network"], "talk", 1),
    "org.gnome.Geary": ("Geary", "Mail as conversations", "The Geary team", False, 20, ["network"], "talk", 300),
    "net.supertuxkart.SuperTuxKart": ("SuperTuxKart", "Race karts", "The SuperTuxKart team", True, 640, ["network"], "play", 2),
    "org.gnome.Mines": ("Mines", "Clear the minefield", "GNOME", True, 4, [], "play", 30),
    "org.gnome.Chess": ("Chess", "Play chess", "GNOME", True, 6, [], "play", 31),
    "net.ankiweb.Anki": ("Anki", "Learn by heart with cards", "Ankitects", False, 160, ["files:home", "network"], "learn", 8),
    "org.stellarium.Stellarium": ("Stellarium", "Look at the night sky", "The Stellarium team", True, 330, ["network"], "learn", 22),
    "org.kde.ktouch": ("KTouch", "Learn to type", "KDE", True, 11, [], "learn", 16),
    "com.github.hugolabe.Wike": ("Wike", "Read Wikipedia", "Hugo Olabera", True, 1, ["network"], "learn", 1),
    "org.gnome.Builder": ("Builder", "Write apps for GNOME", "GNOME", True, 44,
                          ["files:host", "network", "talk:org.freedesktop.Flatpak"], "build", 14),
    "org.gnome.Boxes": ("Boxes", "Run another system in a window", "GNOME", True, 90, ["network", "devices:all"], "build", 33),
    "com.github.johnfactotum.Foliate": ("Foliate", "Read e-books", "John Factotum", True, 7, [], "tools", 1),
    "org.videolan.VLC": ("VLC", "Play any film or song", "VideoLAN", False, 52, ["files:host", "network", "devices:all", "sockets:pulseaudio"],
                         "tools", 210),
    "org.mozilla.firefox": ("Firefox", "Browse the web", "Mozilla", True, 104, ["files:xdg-download", "network", "devices:all", "sockets:pulseaudio"],
                            "tools", 3),
    "org.keepassxc.KeePassXC": ("KeePassXC", "Keep your passwords in one safe", "KeePassXC Team", True, 32,
                                ["files:host", "sockets:ssh-auth"], "tools", 50),
    "fr.handbrake.ghb": ("HandBrake", "Convert a film", "The HandBrake team", True, 24, ["files:host"], "tools", 28),
    "app.drey.Dialect": ("Dialect", "Translate text", "Rafael Mardojai", True, 2, ["network"], "tools", 2),
    "com.vscodium.codium": ("VSCodium", "Write code", "The VSCodium team", False, 130, ["files:host", "network"], "build", 90),
    "org.geany.Geany": ("Geany", "A small code editor", "The Geany team", False, 12, ["files:host"], "build", 120),
    "io.qt.QtCreator": ("Qt Creator", "Write apps with Qt", "The Qt Company", False, 260, ["files:host", "network"], "build", 95),
    "org.gnome.gitg": ("gitg", "Look through a repository", "GNOME", True, 5, ["files:host"], "build", 200),
    "org.gnome.meld": ("Meld", "Compare files", "GNOME", True, 4, ["files:host"], "build", 140),
    "org.zealdocs.Zeal": ("Zeal", "Read documentation offline", "Oleg Shparber", False, 9, ["network"], "build", 180),
    "org.remmina.Remmina": ("Remmina", "Use another computer from here", "The Remmina team", True, 30, ["network"], "build", 92),
    "org.strawberrymusicplayer.strawberry": ("Strawberry", "Play your music", "Jonas Kvinge", True, 22, ["files:xdg-music"],
                                             "tools", 91),
    "fr.free.Homebank": ("HomeBank", "Keep track of money", "Maxime Doyen", True, 8, ["files:home"], "work", 94),
    "com.calibre_ebook.calibre": ("calibre", "Keep your e-books", "Kovid Goyal", True, 210, ["files:home", "network"], "tools", 93),
    "org.luanti.luanti": ("Luanti", "Build worlds from blocks", "The Luanti team", True, 25, ["network"], "play", 96),
    "org.gnome.Sudoku": ("Sudoku", "Fill in the numbers", "GNOME", True, 5, [], "play", 97),
}
SETS = {
    "student": ["org.libreoffice.LibreOffice", "net.ankiweb.Anki", "com.github.johnfactotum.Foliate", "org.stellarium.Stellarium",
                "com.github.xournalpp.xournalpp", "com.github.hugolabe.Wike", "app.drey.Dialect", "org.kde.okular", "org.kde.ktouch"],
    "creator": ["org.kde.krita", "org.gimp.GIMP", "org.inkscape.Inkscape", "org.blender.Blender", "org.kde.kdenlive",
                "com.obsproject.Studio", "org.audacityteam.Audacity", "org.darktable.Darktable", "net.scribus.Scribus",
                "io.lmms.LMMS", "org.musescore.MuseScore", "org.kde.digikam"],
    "developer": ["com.vscodium.codium", "org.gnome.Builder", "org.geany.Geany", "io.qt.QtCreator", "org.gnome.gitg",
                  "org.gnome.meld", "org.gnome.Boxes", "org.zealdocs.Zeal", "org.remmina.Remmina"],
    "home": ["org.mozilla.firefox", "org.mozilla.Thunderbird", "org.videolan.VLC", "org.strawberrymusicplayer.strawberry",
             "org.keepassxc.KeePassXC", "fr.free.Homebank", "com.calibre_ebook.calibre", "net.supertuxkart.SuperTuxKart",
             "org.luanti.luanti", "org.gnome.Chess", "org.gnome.Sudoku", "org.gnome.Mines"],
}
TASKS = [
    ("edit-photos", "create", ["org.gimp.GIMP", "org.darktable.Darktable", "org.kde.digikam"]),
    ("draw-and-paint", "create", ["org.kde.krita", "org.mypaint.MyPaint", "org.inkscape.Inkscape"]),
    ("cut-a-video", "create", ["org.kde.kdenlive", "org.shotcut.Shotcut", "org.openshot.OpenShot"]),
    ("make-music", "create", ["io.lmms.LMMS", "org.musescore.MuseScore", "org.hydrogenmusic.Hydrogen"]),
    ("build-in-3d", "create", ["org.blender.Blender", "org.freecad.FreeCAD", "io.github.guillaumechereau.Goxel"]),
    ("write-a-document", "work", ["org.libreoffice.LibreOffice", "org.gottcode.FocusWriter"]),
    ("sign-a-pdf", "work", ["com.github.xournalpp.xournalpp", "org.kde.okular", "com.github.jeromerobert.pdfarranger"]),
    ("write-mail", "talk", ["org.mozilla.Thunderbird", "org.gnome.Geary"]),
    ("play-a-quick-game", "play", ["net.supertuxkart.SuperTuxKart", "org.gnome.Mines", "org.gnome.Chess"]),
]
COLOURS = ("4f46e5", "0f9d76", "d9480f", "c2255c", "1971c2", "5f3dc4", "2b8a3e", "e67700")
# id: the version here, the new one, what changed, what it newly wants, whether it runs
UPDATES = {
    "org.blender.Blender": ("5.0", "5.1", "Renders hair twice as fast.", [], False),
    "org.mozilla.firefox": ("147.0", "148.0", "Fixes 6 security problems.", [], True),
    "org.inkscape.Inkscape": ("1.4", "1.5", "Shapes snap to each other.", ["files:host"], False),
    "com.obsproject.Studio": ("32.0", "32.1", "Records two screens at once.", [], False),
}
MANY = ["org.blender.Blender", "org.mozilla.firefox", "org.inkscape.Inkscape", "org.libreoffice.LibreOffice",
        "org.mozilla.Thunderbird", "net.supertuxkart.SuperTuxKart", "org.gnome.Mines", "org.freecad.FreeCAD",
        "com.github.johnfactotum.Foliate", "io.lmms.LMMS"]
FAILS = "com.obsproject.Studio"
LATELY = {
    "org.kde.krita": ("5.3", "5.2", "Brushes follow the tilt of the pen.", 1),
    "org.libreoffice.LibreOffice": ("26.2", "25.8", "Opens Word files faster.", 4),
}
INSTEAD = {"photoshop": ("Photoshop", ["org.gimp.GIMP", "org.kde.krita", "org.darktable.Darktable"])}


def drawn(app, kind, picture):
    file = folder / kind / f"{app}.svg"
    if not file.exists():
        file.parent.mkdir(exist_ok=True)
        file.write_text(f'<svg xmlns="http://www.w3.org/2000/svg" {picture}</svg>')
    return str(file)


def icon_of(app):
    if icons and (found := next(icons.glob(app + ".*"), None)):
        return str(found)
    colour, letter = COLOURS[sum(map(ord, app)) % len(COLOURS)], APPS[app][0][0].upper()
    return drawn(app, "icons", f'viewBox="0 0 64 64" width="64" height="64"><rect x="4" y="4" width="56" height="56" '
                 f'rx="14" fill="#{colour}"/><text x="32" y="44" font-family="sans-serif" font-size="34" font-weight="700" '
                 f'fill="#fff" text-anchor="middle">{letter}</text>')


def shot_of(app):
    if shots and (found := next(shots.glob(app + ".*"), None)):
        return str(found)
    colour = COLOURS[sum(map(ord, app)) % len(COLOURS)]
    lines = "".join(f'<rect x="24" y="{70 + 36 * i}" width="{150 - 9 * (i % 4)}" height="12" rx="6" fill="#adb5bd"/>'
                    for i in range(12))
    return drawn(app, "shots", f'viewBox="0 0 960 600" width="960" height="600"><path fill="#f1f3f5" d="M0 0h960v600H0z"/>'
                 f'<path fill="#dee2e6" d="M0 0h960v40H0z"/>{lines}<rect x="220" y="64" width="716" height="512" rx="12" '
                 f'fill="#{colour}"/>')


def described(app, **more):
    name, summary, maker, verified, _, _, place, days = APPS[app]
    row = {"id": app, "name": name, "summary": summary, "developer": maker, "verified": verified, "icon": icon_of(app),
           "version": "3.2.1", "released": dbus.Int64(int(time.time()) - days * DAY)}
    return dbus.Dictionary(row | more, signature="sv")


def listed(ids):
    return dbus.Array([described(app) for app in ids], signature="a{sv}")


def file_named(path, keys=None):
    """The file's answer to LookInside, or only some keys of it."""
    file = json.loads((folder / "files.json").read_text())[Path(path).name]
    typed = {bool: dbus.Boolean, int: dbus.UInt64, str: dbus.String, list: lambda v: dbus.Array(v, signature="s")}
    return dbus.Dictionary({k: typed[type(v)](v) for k, v in file.items() if keys is None or k in keys}, signature="sv")


class Store(dbus.service.Object):
    jobs = []
    # The apps here that came from a file, by id.
    brought = {}
    here = ["org.kde.krita", "org.videolan.VLC"]
    refused = {}
    updates = {}
    lately = {}
    kept = set()
    parts = 0
    # Where an app here came from, and where a job gets its app, when that is not Flathub.
    origin = {}
    # When the day of an app that is tried is over.
    tried = {}
    sources = {}
    reviews = {}

    def __init__(self, *args):
        super().__init__(*args)
        if (folder / "updates").exists():
            self.here = [*self.here, *(i for i in (*UPDATES, *LATELY) if i not in self.here)]
            self.updates, self.lately, self.parts = dict(UPDATES), dict(LATELY), 3
            if ids := (folder / "updates").read_text().split():
                self.updates = {i: UPDATES[i] for i in ids}

        if (folder / "many").exists():
            self.here = [*self.here, *(i for i in MANY if i not in self.here)]

    def note(self, line):
        with (folder / "calls").open("a") as calls:
            calls.write(line + "\n")

    def show(self):
        self.PropertiesChanged(NAME, {"Jobs": self.rows()}, [])

    def rows(self):
        rows = [dbus.Struct((dbus.UInt32(n), kind, app, state, dbus.UInt64(done), dbus.UInt64(total),
                             "" if state != "failed" else "denied" if kind == "remove" else "network", "",
                             self.sources.get(n, "flathub")), signature="usssttsss")
                for n, app, state, done, total, kind in self.jobs]
        return dbus.Array(rows, signature="(usssttsss)", variant_level=1)

    @dbus.service.signal(PROPERTIES, signature="sa{sv}as")
    def PropertiesChanged(self, interface, changed, invalidated):
        pass

    @dbus.service.method(PROPERTIES, in_signature="ss", out_signature="v")
    def Get(self, interface, name):
        if name == "CatalogueState":
            # DIR/state holds "loading" or "failed" for a store that has no list of apps yet.
            state = (folder / "state").read_text().strip() if (folder / "state").exists() else "ready"
            count, reason = (len(APPS), "") if state == "ready" else (0, "network" if state == "failed" else "")
            return dbus.Struct((state, dbus.UInt32(count), dbus.Int64(int(time.time())), reason, ""), signature="suxss")
        return self.rows()

    @dbus.service.method(NAME, in_signature="su", out_signature="aa{sv}")
    def Search(self, query, limit):
        query = query.strip().lower()
        program, ids = INSTEAD.get(query, ("", []))
        if query and not ids:
            ids = [i for i, a in APPS.items() if a[0].lower().startswith(query)]
        if query and not ids:
            ids = [i for i, a in APPS.items() if all(w in f"{a[0]} {a[1]}".lower() for w in query.split())]
        more = {"instead-of": program} if program else {}
        return dbus.Array([described(app, **more) for app in ids[:limit]], signature="a{sv}")

    @dbus.service.method(NAME)
    def Refresh(self):
        self.note("Refresh")
        (folder / "state").unlink(missing_ok=True)
        self.PropertiesChanged(NAME, {"CatalogueState": self.Get(NAME, "CatalogueState")}, [])

    @dbus.service.method(NAME, out_signature="a(su)")
    def Places(self):
        return dbus.Array([(p, dbus.UInt32(sum(a[6] == p for a in APPS.values()))) for p in PLACES], signature="(su)")

    @dbus.service.method(NAME, out_signature="a(ssas)")
    def Tasks(self):
        return dbus.Array(TASKS, signature="(ssas)")

    @dbus.service.method(NAME, in_signature="as", out_signature="aa{sv}")
    def Apps(self, ids):
        return listed([i for i in ids if i in APPS])

    @dbus.service.method(NAME, in_signature="ssuu", out_signature="uaa{sv}")
    def Browse(self, place, order, offset, limit):
        orders = {"new": lambda i: APPS[i][7], "kept": lambda i: (not APPS[i][3], APPS[i][7]), "name": lambda i: APPS[i][0].lower()}
        ids = sorted((i for i, a in APPS.items() if place in ("", a[6])), key=orders[order])
        return dbus.UInt32(len(ids)), listed(ids[offset:offset + limit])

    @dbus.service.method(NAME, in_signature="asu", out_signature="aa{sv}")
    def Similar(self, ids, limit):
        places = {APPS[i][6] for i in ids if i in APPS}
        return listed([i for i, a in APPS.items() if a[6] in places and i not in ids and i not in self.here][:limit])

    @dbus.service.method(NAME, in_signature="s", out_signature="a{sv}")
    def AppPage(self, app):
        name = APPS[app][0]
        return described(
            app, license="GPL-3.0-or-later",
            description=dbus.Array([f"{name} does one job and does it well. This text stands in for what its makers wrote about "
                                    "it, long enough to fill more than one line of the page.", "• Works without an account",
                                    "• Opens the files of other programs"], signature="s"),
            screenshots=dbus.Array([app, app + "#2", app + "#3"], signature="s"),
            links=dbus.Array([("homepage", "https://example.org"), ("bugtracker", "https://example.org/bugs")],
                             signature="(ss)"),
            **{"release-notes": dbus.Array(["Opens large files faster.", "Fixes a crash when you paste text."], signature="s")})

    @dbus.service.method(NAME, out_signature="s")
    def Opinions(self):
        file = folder / "opinions"
        return file.read_text() if file.exists() else "unasked"

    @dbus.service.method(NAME, in_signature="b", out_signature="")
    def AllowOpinions(self, yes):
        self.note(f"AllowOpinions {bool(yes)}")
        (folder / "opinions").write_text("yes" if yes else "no")

    def ask(self, what, app):
        """The services answer only after a yes, and not with a file DIR/silent."""
        self.note(f"{what} {app}")
        if self.Opinions() != "yes" or (folder / "silent").exists():
            raise dbus.DBusException("network: no answer", name=NAME + ".Error.Failed")

    @dbus.service.method(NAME, in_signature="s", out_signature="tt")
    def Downloads(self, app):
        self.ask("Downloads", app)
        return APPS[app][4] * 462, APPS[app][4] * 34_059

    @dbus.service.method(NAME, in_signature="s", out_signature="ataa{sv}")
    def Reviews(self, app):
        self.ask("Reviews", app)
        written = [self.reviews[app]] if app in self.reviews else []
        if app == "org.inkscape.Inkscape":
            return dbus.Array([0] * 5, signature="t"), dbus.Array(written, signature="a{sv}")
        now = int(time.time())
        others = [(5, "Does what I need", "I moved here from a paid program and miss very little. Layers, masks and the export all work the "
                   "way I expect.", "Mira", "3.2.1", 6),
                  (4, "Good, with a rough start", "The tools are all there. It took me an evening to find them, and the panels open where I "
                   "don't want them. After that it stays out of the way.", "tobi", "3.2.0", 31),
                  (2, "Slow with big files", "Fine for small pictures. With 80 megapixels every brush stroke lags on my laptop.", "", "3.0.4", 140)]
        rows = written + [dbus.Dictionary({"stars": dbus.UInt32(n), "title": title, "text": text, "name": name, "version": version,
                                           "at": dbus.Int64(now - days * DAY), "mine": dbus.Boolean(False)}, signature="sv")
                          for n, title, text, name, version, days in others]
        return dbus.Array([133, 46, 39, 71, 426], signature="t"), dbus.Array(rows, signature="a{sv}")

    @dbus.service.method(NAME, in_signature="susss", out_signature="")
    def WriteReview(self, app, stars, title, text, name):
        self.note(f"WriteReview {app} {stars} {title}|{text}|{name}")
        if (folder / "silent").exists():
            raise dbus.DBusException("network: no answer", name=NAME + ".Error.Failed")
        self.reviews[app] = dbus.Dictionary({"stars": dbus.UInt32(stars), "title": title, "text": text, "name": name, "version": "3.2.1",
                                             "at": dbus.Int64(int(time.time()) - 5), "mine": dbus.Boolean(True)}, signature="sv")

    @dbus.service.method(NAME, in_signature="s", out_signature="")
    def TakeBackReview(self, app):
        self.note(f"TakeBackReview {app}")
        del self.reviews[app]

    @dbus.service.method(NAME, in_signature="s", out_signature="s")
    def Picture(self, address):
        return shot_of(address.split("#")[0])

    @dbus.service.method(NAME, out_signature="a(ssssst)")
    def Installed(self):
        rows = [(i, APPS[i][0], "3.2.1", "user", "flathub", dbus.UInt64(APPS[i][4] * 2_400_000)) for i in self.here]
        return dbus.Array(rows, signature="(ssssst)")

    @dbus.service.method(NAME, out_signature="aa{sv}")
    def Yours(self):
        # In the order of the names, as the real store.
        since = dbus.Int64(int(time.time()) - 200 * DAY)
        rows = [described(i, mine=dbus.Boolean(True), bytes=dbus.UInt64(APPS[i][4] * 2_400_000), since=since,
                          source=self.origin.get(i, "flathub"), launch=i,
                          until=dbus.Int64(self.tried.get(i, 0)),
                          permissions=dbus.Array(["full"] if i in self.origin else
                                                 [w for w in APPS[i][5] if w not in self.refused.get(i, set())], signature="s"))
                for i in sorted(self.here, key=lambda i: APPS[i][0].lower())]
        for app, file in self.brought.items():
            row = {k: file[k] for k in ("name", "summary", "version", "icon") if k in file}
            row |= {"id": app, "developer": file.get("maker", ""), "source": "file", "launch": app.split("/")[1], "since": since,
                    "mine": dbus.Boolean(not app.startswith("deb/")), "bytes": file["size"]}
            rows.append(dbus.Dictionary(row, signature="sv"))
        return dbus.Array(rows, signature="a{sv}")

    @dbus.service.method(NAME, in_signature="as", out_signature="at")
    def OwnFiles(self, ids):
        return dbus.Array([dbus.UInt64(APPS[i][4] * 90_000) for i in ids], signature="t")

    @dbus.service.signal(NAME)
    def InstalledChanged(self):
        pass

    @dbus.service.method(NAME, in_signature="s", out_signature="as")
    def Refused(self, app):
        return dbus.Array(sorted(self.refused.get(app, set())), signature="s")

    @dbus.service.method(NAME, in_signature="ssb")
    def Refuse(self, app, word, refuse):
        self.note(f"Refuse {app} {word} {bool(refuse)}")
        words = self.refused.setdefault(app, set())
        (words.add if refuse else words.discard)(word)

    @dbus.service.method(NAME, in_signature="asbu", out_signature="au")
    def RemoveSoon(self, ids, data, seconds):
        self.note(f"RemoveSoon {' '.join(ids)} {bool(data)} {seconds}")
        wait = folder / "undo-seconds"
        jobs = [[len(self.jobs) + 1 + n, str(app), "waiting", 0, 0, "remove"] for n, app in enumerate(ids)]
        self.sources.update({job[0]: self.origin[job[1]] for job in jobs if job[1] in self.origin})
        self.jobs.extend(jobs)
        self.show()

        def go():
            for job in jobs:
                if job[2] == "waiting" and (folder / "stays").exists():
                    job[2] = "failed"
                elif job[2] == "waiting":
                    job[2] = "done"
                    self.here.remove(job[1])
                    self.origin.pop(job[1], None)
                    self.note(f"Removed {job[1]}")
            self.show()
            self.InstalledChanged()
            return False

        GLib.timeout_add_seconds(int(wait.read_text()) if wait.exists() else int(seconds), go)
        return dbus.Array([dbus.UInt32(job[0]) for job in jobs], signature="u")

    @dbus.service.method(NAME, in_signature="s", out_signature="tttas")
    def Offer(self, app):
        # GNOME's apps bring their runtime along until one of them is here.
        shared = 0 if not app.startswith("org.g") or any(i.startswith("org.g") for i in self.here) else 380_000_000
        return (dbus.UInt64(APPS[app][4] * 1000 * 1000 + shared), dbus.UInt64(APPS[app][4] * 2_400_000 + shared * 2),
                dbus.UInt64(shared), dbus.Array(APPS[app][5], signature="s"))

    @dbus.service.method(NAME, in_signature="s", out_signature="aa{sv}")
    def Sources(self, app):
        here = lambda source: dbus.Boolean(app in self.here and self.origin.get(app, "flathub") == source)
        rows = [{"source": "flathub", "version": "3.2.1", "here": here("flathub")}]
        name = (folder / "places").read_text().strip() if (folder / "places").exists() else ""
        if name and APPS[app][0] != "VLC":
            rows.append({"source": "system", "name": name, "version": "3.2.0-2", "here": here("system"),
                         "download": dbus.UInt64(APPS[app][4] * 810_000), "bytes": dbus.UInt64(APPS[app][4] * 2_100_000)})
        if name:
            rows.append({"source": "snap", "here": here("snap")})
        return dbus.Array([dbus.Dictionary(row, signature="sv") for row in rows], signature="a{sv}")

    @dbus.service.method(NAME, in_signature="s", out_signature="a{sv}")
    def SnapOffer(self, app):
        self.note(f"SnapOffer {app}")
        if APPS[app][0] not in ("GIMP", "Krita", "VLC"):
            return dbus.Dictionary({}, signature="sv")
        return dbus.Dictionary({"version": "3.2.1", "download": dbus.UInt64(APPS[app][4] * 1_600_000), "publisher": APPS[app][2],
                                "verified": True, "sandboxed": APPS[app][0] != "VLC"}, signature="sv")

    @dbus.service.method(NAME, in_signature="ss", out_signature="u")
    def InstallFrom(self, app, source):
        return self.bring(app, str(source), f"InstallFrom {app} {source}")

    @dbus.service.method(NAME, in_signature="s", out_signature="u")
    def Install(self, app):
        return self.bring(app, "flathub", f"Install {app}")

    @dbus.service.method(NAME, in_signature="s", out_signature="u")
    def TryOut(self, app):
        self.tried[app] = int(time.time()) + DAY - 30
        return self.bring(app, "flathub", f"TryOut {app}")

    @dbus.service.method(NAME, in_signature="s", out_signature="b")
    def KeepTried(self, app):
        self.note(f"KeepTried {app}")
        was = self.tried.pop(app, None) is not None
        self.InstalledChanged()
        return was

    @dbus.service.method(NAME, out_signature="a(sas)")
    def Sets(self):
        return dbus.Array([(name, dbus.Array([i for i in ids if i in APPS], signature="s")) for name, ids in SETS.items()],
                          signature="(sas)")

    @dbus.service.method(NAME, out_signature="a(ss)")
    def StandIns(self):
        return dbus.Array([("Photoshop", "org.gimp.GIMP"), ("Microsoft Office", "org.libreoffice.LibreOffice"),
                           ("Outlook", "org.mozilla.Thunderbird"), ("Premiere Pro", "org.kde.kdenlive")], signature="(ss)")

    @dbus.service.method(NAME, in_signature="as", out_signature="tt")
    def Together(self, ids):
        size = sum(APPS[i][4] for i in ids if i not in self.here)
        return dbus.UInt64(size * 1000 * 1000 + 380_000_000), dbus.UInt64(size * 2_400_000)

    @dbus.service.method(NAME, in_signature="s", out_signature="a{sv}")
    def LookAt(self, path):
        return file_named(path, ("kind", "size", "whole", "cut", "name", "summary", "version", "maker", "stamp", "system"))

    @dbus.service.method(NAME, in_signature="s", out_signature="a{sv}")
    def LookInside(self, path):
        return file_named(path)

    @dbus.service.method(NAME, in_signature="ssas", out_signature="u")
    def InstallFile(self, path, stamp, accepted):
        self.note(" ".join(["InstallFile", Path(path).name, stamp, *accepted]))
        file = file_named(path)
        app = f"{file['kind']}/{file['name'].lower().replace(' ', '-')}"
        self.sources[len(self.jobs) + 1] = "file"

        def arrived():
            self.brought[app] = file
            self.launcher(app.split("/")[1], file["name"])

        return self.start("install", app, 0 if file["kind"] == "apk" else int(file["size"]), arrived)

    @dbus.service.method(NAME, in_signature="sss")
    def OpenOnce(self, path, stamp, token):
        self.note(f"OpenOnce {Path(path).name} {stamp}")

    def launcher(self, app, name):
        (folder / "applications").mkdir(exist_ok=True)
        (folder / "applications" / f"{app}.desktop").write_text(
            f"[Desktop Entry]\nType=Application\nName={name}\nExec=sh -c 'echo {app} >> {folder}/started'\n")

    def bring(self, app, source, call):
        self.note(call)
        if source != "flathub":
            self.sources[len(self.jobs) + 1] = source

        def arrived():
            if source != "flathub":
                self.origin[app] = source
            self.launcher(app, APPS[app][0])
            self.here.append(app)

        return self.start("install", app, APPS[app][4] * {"system": 810_000, "snap": 1_600_000}.get(source, 1_000_000), arrived)

    def start(self, kind, app, total, arrived):
        """One job at a time, as the real store: the next one waits until the last one ended."""
        job = [len(self.jobs) + 1, app, "waiting", 0, total, kind]
        self.jobs.append(job)
        self.show()

        def step():
            if job[2] == "waiting" and not any(j[2] == "running" for j in self.jobs):
                job[2] = "running"
                if job[0] in self.sources:
                    job[4] = 0
                    self.show()
            elif job[2] == "waiting":
                return True
            elif job[2] != "running":
                return False
            if app.startswith("apk/"):
                if not (folder / "go").exists():
                    return True
            elif job[0] in self.sources and not app.startswith("appimage/") and not (folder / "password").exists():
                return True
            job[4] = total
            stop = total if (folder / "go").exists() else total * 62 // 100
            job[3] = min(job[3] + total // 20, max(stop, job[3]))
            if kind == "update" and app == FAILS and job[3] > total // 3:
                job[2] = "failed"
            elif job[3] == total:
                job[2] = "done"
                arrived()
            self.show()
            if job[2] != "running":
                self.InstalledChanged()
            return True

        GLib.timeout_add(50, step)
        return dbus.UInt32(job[0])

    @dbus.service.method(NAME, out_signature="aa{sv}ut")
    def Updates(self):
        rows = [described(app, version=new, here=old, download=dbus.UInt64(APPS[app][4] * 1000 * 1000),
                          wants=dbus.Array(wants, signature="s"), open=dbus.Boolean(runs), kept=dbus.Boolean(app in self.kept),
                          news=dbus.Array([news], signature="s"))
                for app, (old, new, news, wants, runs) in self.updates.items()]
        return dbus.Array(rows, signature="a{sv}"), dbus.UInt32(self.parts), dbus.UInt64(self.parts * 40_000_000)

    @dbus.service.method(NAME, out_signature="aa{sv}")
    def Updated(self):
        rows = [described(app, version=new, before=old, at=dbus.Int64(int(time.time()) - days * DAY - 60),
                          news=dbus.Array([news], signature="s")) for app, (new, old, news, days) in self.lately.items()]
        return dbus.Array(rows, signature="a{sv}")

    @dbus.service.method(NAME, in_signature="sas", out_signature="u")
    def Update(self, app, accepted):
        self.note(" ".join(["Update", app, *accepted]))

        def arrived():
            old, new, news, *_ = self.updates.pop(app)
            self.lately = {app: (new, old, news, 0)} | self.lately
            self.kept.discard(app)

        return self.start("update", app, APPS[app][4] * 1000 * 1000, arrived)

    @dbus.service.method(NAME, out_signature="u")
    def UpdateShared(self):
        self.note("UpdateShared")

        def arrived():
            self.parts = 0

        return self.start("shared", "", 120_000_000, arrived)

    @dbus.service.method(NAME, in_signature="s", out_signature="u")
    def GoBack(self, app):
        self.note(f"GoBack {app}")

        def arrived():
            new, old, news, _ = self.lately.pop(app)
            self.updates[app] = (old, new, news, [], False)
            self.kept.add(app)

        return self.start("back", app, APPS[app][4] * 1000 * 1000, arrived)

    @dbus.service.method(NAME, in_signature="sb")
    def Keep(self, app, keep):
        self.note(f"Keep {app} {bool(keep)}")
        (self.kept.add if keep else self.kept.discard)(app)

    @dbus.service.method(NAME, in_signature="u", out_signature="")
    def Cancel(self, number):
        self.note(f"Cancel {number}")
        self.jobs[number - 1][2] = "cancelled"
        self.show()


DBusGMainLoop(set_as_default=True)
ownership = dbus.service.BusName(NAME, bus=dbus.SessionBus(), do_not_queue=True)
store = Store(ownership, "/org/andromeda/Store1")
GLib.MainLoop().run()
