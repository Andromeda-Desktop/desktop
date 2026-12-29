#!/usr/bin/env python3
"""andromeda-store over a private bus with the real libflatpak and a small Flathub of its own: a signed repository
with one runtime and four apps, served from this process. Nothing touches the user's Flatpak apps.
Needs flatpak, ostree and gpg. Run: dbus-run-session -- system/tests/store_bus.py [binary]."""
import base64
import gzip
import http.server
import json
import os
import re
import shutil
import socketserver
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

from gi.repository import Gio, GLib

ROOT = Path(__file__).resolve().parent.parent
BIN = sys.argv[1] if len(sys.argv) > 1 else str(ROOT / "target/debug/andromeda-store")
NAME, PATH = "org.andromeda.Store1", "/org/andromeda/Store1"
ARCH = subprocess.run(["flatpak", "--default-arch"], capture_output=True, text=True, check=True).stdout.strip()
RUNTIME = "org.test.Platform"
PNG = b"\x89PNG\r\n\x1a\n" + bytes(64)
CONTEXT = ("[Context]\nshared=network;ipc;\nsockets=x11;wayland;fallback-x11;pulseaudio;\nfilesystems=xdg-pictures:ro;home;\n"
           "[Session Bus Policy]\norg.freedesktop.secrets=talk\n")
# id: (name, summary, metadata, bytes of payload)
APPS = {
    "org.test.Paint": ("Paint", "Draw and paint pictures", CONTEXT, 200_000),
    "org.test.Photos": ("Photos", "Edit photos", "", 200_000),
    "org.test.Huge": ("Huge", "A long download", "", 6_000_000),
    "org.test.Broken": ("Broken", "Its files are missing on the server", "", 300_000),
}


class Server(http.server.ThreadingHTTPServer):
    """Serves the repository; `slow` holds big files back, `gone` answers 404 for these files."""
    daemon_threads = True
    slow = False
    gone = frozenset()


# (path, headers) of every request that reached a server of this test.
HEADERS = []
STORE = re.compile(r"AndromedaStore/\d[\w.]* \(\+https://github\.com/Andromeda-Desktop/desktop\)")


class Handler(http.server.SimpleHTTPRequestHandler):
    def do_GET(self):
        self.server.asked.append(self.path)
        HEADERS.append((self.path, {k.lower(): v for k, v in self.headers.items()}))
        if self.path.lstrip("/") in self.server.gone:
            self.send_error(404)
            return
        super().do_GET()

    def copyfile(self, source, out):
        while chunk := source.read(65536):
            try:
                out.write(chunk)
            except (BrokenPipeError, ConnectionResetError):
                return
            time.sleep(0.05 * self.server.slow)

    def log_message(self, *_):
        pass


def run(*args, env):
    done = subprocess.run([str(a) for a in args], env=env, capture_output=True, text=True)
    if done.returncode:
        sys.exit(f"FAIL: {' '.join(map(str, args))}\n{done.stdout}{done.stderr}")
    return done.stdout


class Opinions(http.server.BaseHTTPRequestHandler):
    """Flathub's download counts and the ratings service, as both answer. Nothing here reaches the real ones."""
    asked, reviews, dead, refuses, slow_to_show = [], [], False, False, False
    # Bytes that every GET gets in place of its answer.
    odd = None
    KEY = "key-of-"

    def answer(self, value, code=200):
        body = value if isinstance(value, bytes) else json.dumps(value).encode()
        self.send_response(code)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        self.asked.append((self.path, {k.lower(): v for k, v in self.headers.items()}, None))
        what, app = self.path.rsplit("/", 1)
        shown = [r for r in self.reviews if r["app_id"] == app and not self.slow_to_show]
        if self.dead:
            self.answer({}, 500)
        elif self.odd is not None:
            self.answer(self.odd)
        elif what == "/stats":
            self.answer({"id": app, "installs_total": 4018969, "installs_last_month": 54486, "installs_per_day": {}})
        elif what == "/odrs/ratings":
            stars = {f"star{n}": sum(r["rating"] == n * 20 for r in shown) for n in range(6)}
            self.answer(stars | {"total": len(shown)} if shown else [])
        else:
            self.answer(shown)

    def do_POST(self):
        sent = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        self.asked.append((self.path, {k.lower(): v for k, v in self.headers.items()}, sent))
        what = self.path.rsplit("/", 1)[1]
        if what == "fetch":
            self.answer([{"app_id": sent["app_id"], "user_hash": sent["user_hash"], "user_skey": self.KEY + sent["user_hash"]}])
        elif self.refuses or sent["user_skey"] != self.KEY + sent["user_hash"]:
            self.answer({"success": False, "msg": "invalid user_skey"})
        elif what == "submit":
            self.reviews.append(review(sent["app_id"], sent["rating"], sent["summary"], sent["description"],
                                       user_hash=sent["user_hash"], user_display=sent["user_display"], version=sent["version"],
                                       locale=sent["locale"], date_created=time.time()))
            self.answer({"success": True, "msg": "created"})
        else:
            self.reviews[:] = [r for r in self.reviews if r["review_id"] != sent["review_id"]]
            self.answer({"success": True, "msg": "removed"})

    def log_message(self, *_):
        pass


def review(app, rating, title, text, **more):
    return {"app_id": app, "rating": rating, "summary": title, "description": text, "user_hash": "someone", "locale": "en_US",
            "user_display": "Ada", "version": "1", "date_created": 1.7e9 + 0.25, "karma_up": 0, "karma_down": 0, "reported": 0,
            "review_id": len(Opinions.reviews) + 1000} | more


class Snapd(http.server.BaseHTTPRequestHandler):
    """What the store asks snapd: one snap for Photos, whose install takes two looks."""
    here, asked, looks = False, [], 0
    SNAP = {"type": "app", "name": "photos", "version": "4.0", "confinement": "classic", "download-size": 700,
            "installed-size": 900, "publisher": {"display-name": "The Photos team", "validation": "verified"},
            "common-ids": ["org.test.Photos"]}

    def answer(self, result, kind="sync", **more):
        body = json.dumps({"type": kind, "result": result, **more}).encode()
        self.send_response(200)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        if self.path == "/v2/find?common-id=org.test.Photos":
            self.answer([self.SNAP])
        elif self.path == "/v2/snaps":
            self.answer([self.SNAP] if Snapd.here else [])
        elif self.path == "/v2/changes/7":
            Snapd.looks += 1
            tasks = [{"kind": "download-snap", "progress": {"done": 700 * (Snapd.looks > 1), "total": 700}}]
            self.answer({"ready": Snapd.looks > 1, "tasks": tasks})
        else:
            self.answer({"kind": "snap-not-found", "message": "no snap"}, "error")

    def do_POST(self):
        wish = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        Snapd.asked.append((self.path, wish, self.headers["X-Allow-Interaction"]))
        Snapd.here, Snapd.looks = wish["action"] == "install", 0
        self.answer(None, "async", change="7")

    def address_string(self):
        return "store"

    def log_message(self, *_):
        pass


def make_repository(tmp, env, shots):
    """The files under tmp/www/repo; returns the public key, the arguments that sign, and what publishes a version."""
    gpg = tmp / "gpg"
    gpg.mkdir(mode=0o700)
    run("gpg", "--homedir", gpg, "--batch", "--passphrase", "", "--quick-gen-key", "store@test", "ed25519", "sign",
        "never", env=env)
    key = next(line.split(":")[9] for line in run("gpg", "--homedir", gpg, "--with-colons", "-k", env=env).splitlines()
               if line.startswith("fpr"))
    www, repo, sign = tmp / "www", tmp / "www/repo", [f"--gpg-sign={key}", f"--gpg-homedir={gpg}"]
    www.mkdir()

    def export(name, metadata, payload, *flags, version="1.2"):
        tree = tmp / "build" / name
        shutil.rmtree(tree, ignore_errors=True)
        files = tree / ("usr" if name == RUNTIME else "files")
        files.mkdir(parents=True)
        (tree / "files").mkdir(exist_ok=True)  # build-export wants it, also for a runtime
        (tree / "metadata").write_text(metadata)
        (files / "payload").write_bytes(os.urandom(payload))
        if name != RUNTIME:
            title, summary, *_ = APPS[name]
            desktop = f"[Desktop Entry]\nType=Application\nName={title}\nExec=true\n"
            (tree / "export/share/applications").mkdir(parents=True)
            (tree / f"export/share/applications/{name}.desktop").write_text(desktop)
            verified = '<value key="flathub::verification::verified">true</value>' if title == "Paint" else ""
            info = files / "share/app-info/xmls"
            info.mkdir(parents=True)
            (info / f"{name}.xml.gz").write_bytes(gzip.compress(
                f'<?xml version="1.0"?><components version="0.8"><component type="desktop-application"><id>{name}</id>'
                f"<name>{title}</name><summary>{summary}</summary><description><p>About {title}.</p></description>"
                f"<categories><category>Graphics</category><category>2DGraphics</category></categories>"
                f"<screenshots><screenshot><image>{shots}/shot.png</image></screenshot><screenshot>"
                f"<image>{shots}/fake.png</image></screenshot></screenshots>"
                f'<releases><release version="{version}" timestamp="1700000000"><description><p>News of {version}.</p>'
                f"</description></release></releases><custom>{verified}</custom>"
                f"</component></components>".encode()))
        run("flatpak", "build-export", "--disable-sandbox", *flags, *sign, repo, tree, "stable", env=env)

    def publish(name, version="1.2", more=""):
        if name == RUNTIME:
            export(RUNTIME, f"[Runtime]\nname={RUNTIME}\nruntime={RUNTIME}/{ARCH}/stable\n", 100_000, "--runtime")
            return
        _, _, context, payload = APPS[name]
        head = f"[Application]\nname={name}\nruntime={RUNTIME}/{ARCH}/stable\ncommand=true\n"
        export(name, head + (context or "[Context]\n" * bool(more)) + more, payload, version=version)

    for name in (RUNTIME, *APPS):
        publish(name)

    def finish():
        run("flatpak", "build-update-repo", *sign, repo, env=env)

    finish()
    public = subprocess.run(["gpg", "--homedir", gpg, "--export", key], capture_output=True, check=True).stdout
    return base64.b64encode(public).decode(), sign, publish, finish


def main():
    missing = [tool for tool in ("flatpak", "ostree", "gpg") if not shutil.which(tool)]
    if missing:
        print(f"SKIP: {', '.join(missing)} not installed")
        sys.exit(77)
    tmp = Path(tempfile.mkdtemp(prefix="andromeda-store-"))
    home = tmp / "home"
    home.mkdir()
    # A runtime folder of its own, where the test says which apps run.
    (tmp / "run").mkdir(mode=0o700)
    env = dict(os.environ, XDG_RUNTIME_DIR=str(tmp / "run"), HOME=str(home), XDG_DATA_HOME=str(home / ".local/share"), XDG_CACHE_HOME=str(home / ".cache"),
               FLATPAK_USER_DIR=str(home / "flatpak"), FLATPAK_SYSTEM_DIR=str(tmp / "system"), XDG_STATE_HOME=str(tmp / "state"), LC_ALL="C.UTF-8",
               FLATPAK_CONFIG_DIR=str(tmp / "etc"), DBUS_SYSTEM_BUS_ADDRESS=os.environ["DBUS_SESSION_BUS_ADDRESS"],
               no_proxy="127.0.0.1", NO_PROXY="127.0.0.1")
    www = tmp / "www"

    def serve(port):
        started = Server(("127.0.0.1", port), lambda *a: Handler(*a, directory=str(www)))
        started.asked = []
        threading.Thread(target=started.serve_forever, daemon=True).start()
        return started

    server = serve(0)
    base = f"http://127.0.0.1:{server.server_port}"
    key, sign, publish, finish = make_repository(tmp, env, base)
    (www / "shot.png").write_bytes(PNG)
    (www / "fake.png").write_text("<html>not a picture</html>")
    (www / "flathub.flatpakrepo").write_text(
        f"[Flatpak Repo]\nTitle=Flathub\nUrl={base}/repo/\nGPGKey={key}\n")
    env["ANDROMEDA_STORE_REPO_FILE"] = f"{base}/flathub.flatpakrepo"

    env["ANDROMEDA_STORE_OS"] = env["ANDROMEDA_STORE_SNAPD"] = str(tmp / "nothing")
    log = tmp / "daemon.log"
    daemon, helper = subprocess.Popen([BIN], env=env, stderr=log.open("w")), None
    bus = Gio.bus_get_sync(Gio.BusType.SESSION)

    def fail(message):
        daemon.kill()
        if helper:
            helper.kill()
        print(f"FAIL: {message}\n{log.read_text()}")
        sys.exit(1)

    def call(method, sig=None, *args, iface=NAME, error=None):
        # NO_AUTO_START: an installed store must not answer for the one under test.
        try:
            value = bus.call_sync(NAME, PATH, iface, method, GLib.Variant(sig, args) if sig else None, None,
                                  Gio.DBusCallFlags.NO_AUTO_START, 30000, None).unpack()
        except GLib.Error as e:
            if error and f"{NAME}.Error.{error}" in e.message:
                return None
            fail(f"{method}{args}: {e.message}")
        if error:
            fail(f"{method}{args}: expected {error}, got {value}")
        return value[0] if len(value) == 1 else value

    def owned():
        bus_name = "org.freedesktop.DBus"
        return bus.call_sync(bus_name, "/org/freedesktop/DBus", bus_name, "NameHasOwner", GLib.Variant("(s)", (NAME,)),
                             None, Gio.DBusCallFlags.NONE, 5000, None).unpack()[0]

    def prop(name):
        return call("Get", "(ss)", NAME, name, iface="org.freedesktop.DBus.Properties")

    def until(what, check, seconds=30):
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            if found := check():
                return found
            time.sleep(0.02)
        fail(f"timed out: {what}; jobs {prop('Jobs')}; catalogue {prop('CatalogueState')}")

    def job(number):
        return next((j for j in prop("Jobs") if j[0] == number), None)

    def ended(number, state):
        found = until(f"job {number} ends", lambda: (j := job(number)) and j[3] not in ("waiting", "running") and j)
        if found[3] != state:
            fail(f"job {number}: {found}, expected {state}")
        return found

    def installed():
        return {row[0]: row for row in call("Installed")}

    def check(what, good):
        if not good:
            fail(what)
        print(f"ok: {what}")

    try:
        until("the name", owned)
        state = until("the catalogue", lambda: (s := prop("CatalogueState"))[0] in ("ready", "failed") and s)
        check("a new computer gets Flathub and its catalogue by itself", state[0] == "ready" and state[1] == len(APPS))

        found = call("Search", "(su)", "edit photos", 5)
        check("search finds an app by what it does", [a["id"] for a in found] == ["org.test.Photos"])
        paint = call("AppPage", "(s)", "org.test.Paint")
        check("an app page comes from the disk", paint["description"] == ["About Paint."] and paint["verified"]
              and paint["version"] == "1.2" and paint["source"] == "flathub" and not found[0]["verified"])
        download, on_disk, shared, permissions = call("Offer", "(s)", "org.test.Paint")
        check("the offer counts the runtime an app needs", download > 300_000 and on_disk > 300_000
              and 100_000 < shared < 200_000)
        check("the offer names the microphone and the saved passwords, and no X11 where Wayland is", permissions == [
            "files:home", "files:xdg-pictures:ro", "network", "sockets:pulseaudio", "talk:org.freedesktop.secrets"])
        check("no permissions reads as fully sandboxed", call("Offer", "(s)", "org.test.Photos")[3] == [])
        photos = call("Offer", "(s)", "org.test.Photos")
        both = call("Together", "(as)", ["org.test.Paint", "org.test.Photos", "org.test.No"])
        check("apps together count what they share once", both[0] == download + photos[0] - shared)
        check("asking for an offer installs nothing", not installed())

        check("every app stands in one place", dict(call("Places"))["create"] == len(APPS)
              and sum(n for _, n in call("Places")) == len(APPS))
        total, part = call("Browse", "(ssuu)", "create", "name", 1, 2)
        check("a place opens part by part", total == len(APPS) and [a["name"] for a in part] == ["Huge", "Paint"])
        check("apps come by id", [a["id"] for a in call("Apps", "(as)", ["org.test.Paint", "org.test.No"])]
              == ["org.test.Paint"])
        shot, fake = paint["screenshots"]
        file = Path(call("Picture", "(s)", shot))
        check("a screenshot is fetched once and kept", file.read_bytes() == PNG and home / ".cache" in file.parents
              and call("Picture", "(s)", shot) == str(file) and server.asked.count("/shot.png") == 1)
        call("Picture", "(s)", fake, error="Failed")
        call("Picture", "(s)", "https://example.org/a.png", error="Failed")
        check("nothing but Flathub's pictures is kept", list(file.parent.iterdir()) == [file])

        for bad in ("org.test.Nothing", "../../etc", "", RUNTIME):
            call("Install", "(s)", bad, error="UnknownApp")
            call("Remove", "(sb)", bad, True, error="NotInstalled")
        check("only apps of the catalogue install, only installed apps are removed", not prop("Jobs"))

        # A file of Broken is missing on the server: the app fails, the one behind it still installs.
        ref = (www / f"repo/refs/heads/app/org.test.Broken/{ARCH}/stable").read_text().strip()
        payload = run("ostree", f"--repo={www / 'repo'}", "ls", "-C", ref, "/files/payload", env=env).split()[4]
        server.gone = frozenset({f"repo/objects/{payload[:2]}/{payload[2:]}.filez"})
        first, broken, last = (call("Install", "(s)", f"org.test.{n}") for n in ("Paint", "Broken", "Photos"))
        check("asking twice is one job", call("Install", "(s)", "org.test.Photos") == last)
        done = ended(first, "done")
        check("the download is counted in full, as the offer said", done[4] == done[5] == download)
        lost = ended(broken, "failed")
        check("a failure says why", lost[6] in ("network", "gone", "other") and lost[7])
        ended(last, "done")
        apps = installed()
        check("a failed app never stops the next one", set(apps) == {"org.test.Paint", "org.test.Photos"})
        more = call("Offer", "(s)", "org.test.Huge")
        check("a runtime that is here is not counted again", more[0] > 6_000_000 and more[2] == 0)
        check("installs belong to the user", apps["org.test.Paint"][1:5] == ("Paint", "1.2", "user", "flathub"))
        check("the launcher gets a desktop file",
              (home / "flatpak/exports/share/applications/org.test.Paint.desktop").exists())
        close = call("Similar", "(asu)", ["org.test.Paint"], 9)
        check("similar apps are ones that are not here yet", {a["id"] for a in close} == {"org.test.Huge", "org.test.Broken"})
        call("Refuse", "(ssb)", "org.test.Paint", "files:home", True)
        call("Refuse", "(ssb)", "org.test.Paint", "network", True)
        call("Refuse", "(ssb)", "org.test.Paint", "shared=x", True, error="Failed")
        shown = run("flatpak", "override", "--user", "--show", "org.test.Paint", env=env)
        check("Flatpak itself reads what was taken from an app", "filesystems=!home;" in shown and "!network" in shown
              and set(call("Refused", "(s)", "org.test.Paint")) == {"files:home", "network"})
        call("Refuse", "(ssb)", "org.test.Paint", "files:home", False)
        call("Refuse", "(ssb)", "org.test.Paint", "network", False)
        check("and what it got back", call("Refused", "(s)", "org.test.Paint") == [])
        again = ended(call("Install", "(s)", "org.test.Paint"), "done")
        check("installing what is there is done at once", again[6] == "")

        # New versions: Paint as before, Photos with a wish for more, the runtime by itself.
        check("nothing newer, nothing to update", call("Updates") == ([], 0, 0) and call("Updated") == [])
        time.sleep(1)  # Flatpak looks at the time of the list, in seconds
        publish("org.test.Paint", "1.3")
        publish("org.test.Photos", "2.0", "shared=network;\nfilesystems=home;\n")
        publish(RUNTIME)
        finish()
        call("Refresh")
        until("the new list", lambda: call("AppPage", "(s)", "org.test.Paint")["version"] == "1.3")

        def updates():
            return {row["id"]: row for row in call("Updates")[0]}

        apps, parts, size = call("Updates")
        paint, photos = ({row["id"]: row for row in apps}[f"org.test.{n}"] for n in ("Paint", "Photos"))
        check("every app with a newer version is named", len(apps) == 2 and (paint["here"], paint["version"]) == ("1.2", "1.3")
              and paint["news"] == ["News of 1.3."] and paint["download"] > 100_000 and not paint["open"])
        check("an update says what it newly wants", paint["wants"] == [] and photos["wants"] == ["files:home", "network"])
        check("shared parts are counted by themselves", parts == 1 and size > 50_000)
        call("Keep", "(sb)", "org.test.Photos", True)
        check("a version can be kept back", updates()["org.test.Photos"]["kept"] and not updates()["org.test.Paint"]["kept"])
        run("flatpak", "update", "--user", "-y", "--noninteractive", "org.test.Photos", env=env)
        check("also from Flatpak itself", installed()["org.test.Photos"][2] == "1.2")
        done = ended(call("Update", "(sas)", "org.test.Paint", []), "done")
        check("an update is counted in full", done[1] == "update" and done[4] == done[5] > 100_000)
        check("the new version is here", installed()["org.test.Paint"][2] == "1.3" and "org.test.Paint" not in updates())
        past = call("Updated")
        check("the version before is remembered", [(a["id"], a["version"], a["before"]) for a in past]
              == [("org.test.Paint", "1.3", "1.2")] and time.time() - past[0]["at"] < 60)
        ended(call("GoBack", "(s)", "org.test.Paint"), "done")
        check("the way back brings it", installed()["org.test.Paint"][2] == "1.2" and call("Updated") == [])
        check("and it stays there", updates()["org.test.Paint"]["kept"])
        run("flatpak", "update", "--user", "-y", "--noninteractive", env=env)
        check("also when Flatpak updates the rest", {i: a[2] for i, a in installed().items()}
              == {"org.test.Paint": "1.2", "org.test.Photos": "1.2"} and call("Updates")[1] == 0)
        check("a second way back has nowhere to go", ended(call("GoBack", "(s)", "org.test.Paint"), "failed")[7])
        time.sleep(1)
        publish("org.test.Paint", "1.4")
        publish(RUNTIME)
        finish()
        call("Refresh")
        until("the next list", lambda: call("AppPage", "(s)", "org.test.Paint")["version"] == "1.4")
        check("the version after the one kept back is offered", not updates()["org.test.Paint"]["kept"])
        ended(call("UpdateShared"), "done")
        check("shared parts update by themselves", call("Updates")[1:] == (0, 0) and len(updates()) == 2)
        def masks():
            return run("flatpak", "mask", "--user", env=env)

        before = masks()
        for allowed in ([], ["network"]):
            refused = ended(call("Update", "(sas)", "org.test.Photos", allowed), "failed")
            check("a version that wants more than was allowed does not come",
                  refused[6] == "permissions" and installed()["org.test.Photos"][2] == "1.2")
        check("and it stays kept back as it was", masks() == before and updates()["org.test.Photos"]["kept"])
        server.slow = 20
        call("Update", "(sas)", "org.test.Photos", updates()["org.test.Photos"]["wants"])
        until("it may move for its update", lambda: masks() != before)
        daemon.kill()
        daemon.wait(10)
        server.slow = False
        check("a killed store leaves it free", masks() != before)
        daemon = subprocess.Popen([BIN], env=env, stderr=log.open("a"))
        until("the name", owned)
        check("the next one keeps it back again", masks() == before and updates()["org.test.Photos"]["kept"]
              and installed()["org.test.Photos"][2] == "1.2")
        ended(call("Update", "(sas)", "org.test.Photos", updates()["org.test.Photos"]["wants"]), "done")
        check("asking for a version kept back brings it", installed()["org.test.Photos"][2] == "2.0")
        run("flatpak", "mask", "--user", "--remove", f"app/org.test.Paint/{ARCH}/stable", env=env)
        run("flatpak", "update", "--user", "-y", "--noninteractive", env=env)
        check("an update by another program can be taken back too", [(a["id"], a["before"]) for a in call("Updated")][0]
              == ("org.test.Paint", "1.2"))
        call("Update", "(sas)", "org.test.Huge", [], error="NotInstalled")

        check("an app that wants nothing", call("Offer", "(s)", "org.test.Huge")[3] == [])
        time.sleep(1)
        publish("org.test.Huge", "1.3", "filesystems=home;\n")
        finish()
        daemon.terminate()
        daemon.wait(10)
        daemon = subprocess.Popen([BIN], env=env, stderr=log.open("a"))
        until("the name", owned)
        refused = ended(call("Install", "(s)", "org.test.Huge"), "failed")
        check("a version that came since and wants more than was shown is not installed",
              refused[6] == "permissions" and refused[4] == 0 and "org.test.Huge" not in installed())
        check("the next look shows it", call("Offer", "(s)", "org.test.Huge")[3] == ["files:home"])

        server.slow = True
        huge = call("Install", "(s)", "org.test.Huge")
        behind = call("Install", "(s)", "org.test.Broken")
        moving = until("progress", lambda: (j := job(huge))[4] > 0 and j)
        check("a running download shows its progress", moving[3] == "running" and moving[4] < moving[5])
        call("Cancel", "(u)", behind)
        check("a waiting job leaves the line", job(behind)[3] == "cancelled")
        started = time.monotonic()
        call("Cancel", "(u)", huge)
        ended(huge, "cancelled")
        check("a running download stops soon", time.monotonic() - started < 5 and "org.test.Huge" not in installed())
        server.slow = False

        data = home / ".var/app/org.test.Paint/data"
        kept = home / ".var/app/org.test.Photos/data"
        for folder in (data, kept):
            folder.mkdir(parents=True)
        (kept / "song").write_bytes(b"x" * 50_000)
        yours = {row["id"]: row for row in call("Yours")}
        check("your apps are listed with what they may touch", set(yours) == {"org.test.Paint", "org.test.Photos"}
              and yours["org.test.Photos"]["permissions"] == ["files:home", "network"] and yours["org.test.Photos"]["mine"]
              and yours["org.test.Photos"]["bytes"] > 100_000 and time.time() - yours["org.test.Photos"]["since"] < 600)
        check("and what their own files take", call("OwnFiles", "(as)", ["org.test.Photos", "org.test.No"])[0] >= 50_000)
        call("RemoveSoon", "(asbu)", ["org.test.Photos", "org.test.No"], False, 1, error="NotInstalled")
        both = call("RemoveSoon", "(asbu)", ["org.test.Paint", "org.test.Photos"], False, 2)
        time.sleep(0.5)
        check("a removal waits to be taken back", [job(n)[3] for n in both] == ["waiting", "waiting"])
        for n in both:
            call("Cancel", "(u)", n)
        time.sleep(2)
        check("and then nothing happened", [job(n)[3] for n in both] == ["cancelled", "cancelled"] and len(installed()) == 2)
        call("Keep", "(sb)", "org.test.Paint", False)
        run("flatpak", "mask", "--user", "org.test.Paint", env=env)
        ended(call("Remove", "(sb)", "org.test.Paint", True), "done")
        check("a removed app is not kept back when it comes again", "org.test.Paint" not in run("flatpak", "mask", "--user", env=env))
        runtime = home / f"flatpak/runtime/{RUNTIME}"
        check("a removal takes the app and its files", "org.test.Paint" not in installed() and not data.parent.exists())
        check("a runtime another app uses stays", runtime.exists())
        ended(call("RemoveSoon", "(asbu)", ["org.test.Photos"], False, 1)[0], "done")
        check("files stay unless asked for", kept.exists())
        check("the last app takes its runtime along", not (runtime / ARCH / "stable").exists())

        server.shutdown()
        server.server_close()
        call("Refresh")
        state = until("the failed fetch", lambda: (s := prop("CatalogueState"))[0] == "failed" and s)
        check("offline the store still finds apps", state[3] == "network" and state[1] == len(APPS)
              and call("Search", "(su)", "paint", 5))
        lost = ended(call("Install", "(s)", "org.test.Paint"), "failed")
        check("an install without a connection says so", lost[6] == "network")
        server = serve(server.server_port)
        call("Refresh")
        until("the next fetch", lambda: prop("CatalogueState")[0] == "ready")
        check("the next good fetch clears the error", prop("CatalogueState")[3:] == ("", ""))

        # An app that Flathub did not sign, in Flathub's own list; then a list that Flathub did not sign.
        repo = www / "repo"
        run("ostree", f"--repo={repo}", "commit", f"--branch=app/org.test.Photos/{ARCH}/stable", "--orphan",
            f"--tree=ref={ref}", "--add-metadata-string=xa.metadata=" + (tmp / "build/org.test.Photos/metadata").read_text(),
            env=env)
        run("flatpak", "build-update-repo", *sign, repo, env=env)
        call("Offer", "(s)", "org.test.Photos")  # it wants more than when it was last shown
        bad = ended(call("Install", "(s)", "org.test.Photos"), "failed")
        check("an app without Flathub's signature is refused", bad[6] == "signature" and not installed())
        for signed in (repo / "summary.sig", *repo.glob("summary.idx*")):
            signed.unlink()
        run("ostree", f"--repo={repo}", "summary", "-u", env=env)
        ended(call("Install", "(s)", "org.test.Paint"), "failed")
        check("a list without Flathub's signature is refused", not installed())

        call("ClearEnded")
        check("ended jobs can be cleared", not prop("Jobs"))
        daemon.terminate()
        check("the daemon stops cleanly", daemon.wait(10) == 0)
        daemon = subprocess.Popen([BIN], env=env, stderr=log.open("a"))
        until("the name", owned)
        check("the call that starts the daemon already finds apps", call("Search", "(su)", "paint", 5))
        check("Flathub is the only place where nothing else is set up",
              [(row["source"], row["here"]) for row in call("Sources", "(s)", "org.test.Paint")] == [("flathub", False)])

        # A day of four seconds, with the notice two seconds before its end.
        publish("org.test.Photos")
        finish()
        daemon.terminate()
        daemon.wait(10)
        calls, press, trials = tmp / "notices", tmp / "press", tmp / "state/andromeda/store/trials"
        calls.write_text("")
        helper = subprocess.Popen([sys.executable, str(ROOT / "tests/mock_notices.py"), str(calls), str(press)],
                                  stdout=subprocess.PIPE, text=True)
        helper.stdout.readline()
        daemon = subprocess.Popen([BIN], env=env | {"ANDROMEDA_STORE_TRIAL": "4,2"},
                                  stderr=log.open("a"))
        until("the name", owned)
        paint, photos = (home / f".var/app/org.test.{app}/config/kept" for app in ("Paint", "Photos"))

        def own(file):
            file.parent.mkdir(parents=True, exist_ok=True)
            file.write_text("mine")

        def notices():
            return [json.loads(line) for line in calls.read_text().splitlines()]

        def day_of(app):
            return {row["id"]: row.get("until") for row in call("Yours")}.get(f"org.test.{app}")

        check("Flathub has no app of the sets here", call("Sets") == [] and call("StandIns") == [])
        own(photos)
        for app in ("Paint", "Photos"):
            ended(call("TryOut", "(s)", f"org.test.{app}"), "done")
        check("an app that is tried says when it goes", 0 < day_of("Paint") - time.time() <= 4 and trials.exists())
        call("TryOut", "(s)", "org.test.Paint", error="Failed")
        until("two notices", lambda: len(notices()) == 2)
        first = notices()[0]
        check("a notice comes before, with a way to keep it", first[2] == "Paint goes in an hour" and first[4] == ["keep", "Keep it"])
        press.write_text(str(first[1]))
        until("the app is kept", lambda: "org.test.Photos" in installed() and day_of("Paint") is None)
        until("the other one goes", lambda: list(installed()) == ["org.test.Paint"])
        until("nobody tries anything", lambda: not trials.exists() and ["Close", 2] in notices())
        check("files from before the trial stay", photos.exists() and ["Close", 1] in notices())
        ended(call("Remove", "(sb)", "org.test.Paint", False), "done")
        shutil.rmtree(home / ".var/app/org.test.Photos")
        ended(call("TryOut", "(s)", "org.test.Photos"), "done")
        own(photos)
        until("it goes too", lambda: not installed())
        until("nobody tries anything", lambda: not trials.exists())
        check("files of the trial go with it", not photos.parent.parent.exists())
        check("what is gone cannot be kept", call("KeepTried", "(s)", "org.test.Photos") is False)

        def behind_a_download():
            """Tries Photos, with a long download in line when its day ends: (the download, the removal that waits)."""
            shown = sum(row[0] == "Notify" for row in notices())
            ended(call("TryOut", "(s)", "org.test.Photos"), "done")
            own(photos)
            until("the notice", lambda: sum(row[0] == "Notify" for row in notices()) > shown)
            server.slow = 4
            huge = call("Install", "(s)", "org.test.Huge")
            removal = until("its removal waits in line", lambda: next(
                (j for j in prop("Jobs") if j[1] == "remove" and j[3] == "waiting"), None))
            return huge, removal[0]

        def stop_download(number):
            call("Cancel", "(u)", number)
            ended(number, "cancelled")
            server.slow = False

        server.slow = 4
        huge, tried = call("Install", "(s)", "org.test.Huge"), call("TryOut", "(s)", "org.test.Paint")
        check("an install takes the place of a trial in line", call("InstallFrom", "(ss)", "org.test.Paint", "flathub") == tried)
        stop_download(huge)
        ended(tried, "done")
        check("and the app is there for good", day_of("Paint") is None and not trials.exists())
        ended(call("Remove", "(sb)", "org.test.Paint", True), "done")

        huge, removal = behind_a_download()
        check("a trial can be kept while its removal waits", call("KeepTried", "(s)", "org.test.Photos") is True)
        ended(removal, "cancelled")
        stop_download(huge)
        check("then the app and its files stay", "org.test.Photos" in installed() and photos.exists() and not trials.exists())
        ended(call("Remove", "(sb)", "org.test.Photos", True), "done")

        huge, removal = behind_a_download()
        running = tmp / "run/.flatpak/4711"
        running.mkdir(parents=True)
        (running / "info").write_text("[Application]\nname=org.test.Photos\n")
        (running / "pid").write_text(str(os.getpid()))
        stop_download(huge)
        ended(removal, "cancelled")
        check("an app that is open when its turn comes stays", "org.test.Photos" in installed() and photos.exists()
              and trials.exists())
        shutil.rmtree(running)
        until("it goes once it is closed", lambda: not installed() and not trials.exists())
        helper.kill()

        # What others make of an app. Both services are the stand-in above.
        daemon.terminate()
        daemon.wait(10)
        opinions = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Opinions)
        threading.Thread(target=opinions.serve_forever, daemon=True).start()
        env["ANDROMEDA_STORE_OPINIONS"] = f"http://127.0.0.1:{opinions.server_port}"
        cache, state = home / ".cache/andromeda/store/opinions", tmp / "state/andromeda/store"

        def restart():
            """Forgets that a service failed a moment ago."""
            daemon.terminate()
            daemon.wait(10)
            started = subprocess.Popen([BIN], env=env, stderr=log.open("a"))
            until("the name", owned)
            return started

        daemon = subprocess.Popen([BIN], env=env, stderr=log.open("a"))
        until("the name", owned)
        Opinions.reviews += [review("org.test.Paint", 80, "Good", "It draws what I want."),
                             review("org.test.Paint", 100, "Gut", "Malt alles.", locale="de_DE")]
        check("nobody was asked yet", call("Opinions") == "unasked")
        for _ in range(2):
            call("Downloads", "(s)", "org.test.Paint", error="Failed")
            call("Reviews", "(s)", "org.test.Paint", error="Failed")
            call("WriteReview", "(susss)", "org.test.Paint", 4, "Nice", "Long enough to be one.", "A", error="Failed")
            call("AllowOpinions", "(b)", False)
        check("without a yes nothing is asked", call("Opinions") == "no" and Opinions.asked == [])
        call("AllowOpinions", "(b)", True)
        check("looking at the store asks nothing", call("Opinions") == "yes" and call("Search", "(su)", "paint", 5)
              and call("AppPage", "(s)", "org.test.Paint") and Opinions.asked == [])
        check("the downloads of an app", call("Downloads", "(s)", "org.test.Paint") == (54486, 4018969))
        stars, reviews = call("Reviews", "(s)", "org.test.Paint")
        check("its ratings, and the reviews one can read", stars == [0, 0, 0, 1, 1] and [r["title"] for r in reviews] == ["Good"]
              and reviews[0] == {"stars": 4, "title": "Good", "text": "It draws what I want.", "name": "Ada", "version": "1",
                                 "at": 1700000000, "mine": False})
        first = list(Opinions.asked)
        check("each is asked for this one app only", [path for path, *_ in first]
              == ["/stats/org.test.Paint", "/odrs/ratings/org.test.Paint", "/odrs/app/org.test.Paint"])
        check("and hears nothing about the person", all(set(headers) <= {"host", "user-agent", "accept", "accept-encoding"}
              and STORE.fullmatch(headers["user-agent"]) for _, headers, _ in first))
        daemon = restart()
        call("Downloads", "(s)", "org.test.Paint")
        call("Reviews", "(s)", "org.test.Paint")
        check("a day's answers are kept", Opinions.asked == first)
        call("Downloads", "(s)", "org.test.Nothing", error="UnknownApp")
        check("only apps of the store are asked about", Opinions.asked == first)
        check("nobody rated it", call("Reviews", "(s)", "org.test.Photos") == ([0] * 5, [])
              and Opinions.asked.pop()[0] == "/odrs/ratings/org.test.Photos")

        call("WriteReview", "(susss)", "org.test.Paint", 4, "Nice", "Long enough to be one.", "A", error="Failed")
        left = state / "trials"
        left.write_text("[org.test.Paint]\nends=1\nfresh=true\n")
        ended(call("Install", "(s)", "org.test.Paint"), "done")
        until("an install for good ends an old trial of the app", lambda: not left.exists())
        for stars, title, text, name in ((0, "Nice", "Long enough to be one.", "A"), (6, "Nice", "Long enough to be one.", "A"),
                                         (4, "N", "Long enough to be one.", "A"), (4, "Nice", "Short", "A"),
                                         (4, "Nice", "Long enough to be one.", " ")):
            call("WriteReview", "(susss)", "org.test.Paint", stars, title, text, name, error="Failed")
        check("only an app that is here gets a review, and only a whole one", Opinions.asked == first)
        Opinions.refuses = True
        call("WriteReview", "(susss)", "org.test.Paint", 4, "Nice", "Long enough to be one.", "A", error="Failed")
        check("a refused review leaves nothing behind", "org.test.Paint" not in (state / "reviews").read_text())
        Opinions.refuses, Opinions.slow_to_show = False, True
        call("WriteReview", "(susss)", "org.test.Paint", 4, " Nice ", "Long enough to be one.", "A")
        _, reviews = call("Reviews", "(s)", "org.test.Paint")
        check("a review shows at once, before the service shows it", [(r["title"], r["mine"], r["stars"]) for r in reviews] == [("Nice", True, 4)])
        Opinions.slow_to_show = False
        sent = next(message for path, _, message in reversed(Opinions.asked) if path.endswith("submit"))
        check("what it sends", {k: v for k, v in sent.items() if not k.startswith("user_")} == {
            "app_id": "org.test.Paint", "locale": sent["locale"], "distro": sent["distro"], "version": "1.4",
            "summary": "Nice", "description": "Long enough to be one.", "rating": 80} and sent["user_display"] == "A")
        call("WriteReview", "(susss)", "org.test.Paint", 4, "Again", "Long enough to be one.", "A", error="Failed")
        ended(call("Install", "(s)", "org.test.Photos"), "done")
        call("WriteReview", "(susss)", "org.test.Photos", 5, "Fine", "Long enough to be one.", "A")
        mine = [r for r in Opinions.reviews if r["user_hash"] != "someone"]
        check("two reviews have two identities", len({r["user_hash"] for r in mine}) == 2 == len(mine))
        check("the notes about them are for this user only", (state / "reviews").stat().st_mode & 0o77 == 0)
        shutil.rmtree(cache)
        call("TakeBackReview", "(s)", "org.test.Paint")
        check("it can be taken back", [r["summary"] for r in Opinions.reviews] == ["Good", "Gut", "Fine"]
              and not any(r["mine"] for r in call("Reviews", "(s)", "org.test.Paint")[1]))
        call("TakeBackReview", "(s)", "org.test.Paint", error="Failed")
        check("the review of the other app is still ours", call("Reviews", "(s)", "org.test.Photos")[1][0]["mine"])

        shutil.rmtree(cache)
        Opinions.dead = True
        count = len(Opinions.asked)
        for _ in range(3):
            call("Downloads", "(s)", "org.test.Paint", error="Failed")
            call("Reviews", "(s)", "org.test.Paint", error="Failed")
        check("a service that fails is left alone for a while", len(Opinions.asked) == count + 2)
        Opinions.dead = False
        # The services change, or something in between answers for them.
        for odd in (b"", b"<html>Just a moment...</html>", b"[]x", b"{}", b"null", b'{"error": "moved"}',
                    b'{"installs_total": "4018969", "installs_last_month": "54486", "star1": "1", "total": 1}',
                    b'{"installs_total": -1, "installs_last_month": -1, "star1": -1, "star2": 0, "star3": 0, "star4": 0, "star5": 0}'):
            Opinions.odd = odd
            daemon = restart()
            call("Downloads", "(s)", "org.test.Paint", error="Failed")
            call("Reviews", "(s)", "org.test.Paint", error="Failed")
        check("a changed or broken answer is no count and no rating, and is not kept",
              not list(cache.glob("org.test.Paint.*")))
        Opinions.odd = None
        daemon = restart()
        check("the next good answer counts at once", call("Downloads", "(s)", "org.test.Paint") == (54486, 4018969)
              and sum(call("Reviews", "(s)", "org.test.Paint")[0]) == 2)
        for app in ("Paint", "Photos"):
            ended(call("Remove", "(sb)", f"org.test.{app}", False), "done")

        # A computer with Arch's packages and with snaps. The password part is a stand-in (apps_bus.py tests the real one).
        daemon.terminate()
        daemon.wait(10)
        stubs, here, error = tmp / "stubs", tmp / "here", tmp / "error"
        stubs.mkdir()
        here.write_text("")
        (stubs / "pacman").write_text(f"""#!/bin/sh
case "$1" in
  -Q) cat {here} ;;
  -Qi) printf 'Name            : paint\\nVersion         : 9.1-1\\nInstalled Size  : 2.00 KiB\\n\\n' ;;
  -Si) printf 'Name            : paint\\nVersion         : 9.1-1\\nInstalled Size  : 1.50 MiB\\n' ;;
  -S) printf 'lib 100\\npaint 2000\\n' ;;
esac
""")
        (stubs / "pacman").chmod(0o755)
        (tmp / "os-release").write_text('NAME="Arch Linux"\nID=arch\n')
        (tmp / "extra.xml").write_text('<components><component type="desktop-application"><id>org.test.Paint</id><launchable type="desktop-id">paint.desktop</launchable>'
                                       "<pkgname>paint</pkgname></component></components>")
        snapd = socketserver.ThreadingUnixStreamServer(str(tmp / "snapd"), Snapd)
        threading.Thread(target=snapd.serve_forever, daemon=True).start()
        helper = subprocess.Popen([sys.executable, str(ROOT / "tests/mock_apps_helper.py"), str(here), str(error)],
                                  stdout=subprocess.PIPE, text=True)
        helper.stdout.readline()
        env.update(PATH=f"{stubs}:{env['PATH']}", ANDROMEDA_STORE_OS=str(tmp / "os-release"),
                   ANDROMEDA_STORE_PACKAGES=str(tmp / "extra.xml"), ANDROMEDA_STORE_SNAPD=str(tmp / "snapd"),
                   DBUS_SYSTEM_BUS_ADDRESS=os.environ["DBUS_SESSION_BUS_ADDRESS"])
        daemon = subprocess.Popen([BIN], env=env, stderr=log.open("a"))
        until("the name", owned)

        def places(app):
            return {row["source"]: row for row in call("Sources", "(s)", f"org.test.{app}")}

        paint, photos = places("Paint"), places("Photos")
        check("the distribution's package is a second place", list(paint) == ["flathub", "system", "snap"]
              and paint["system"] == {"source": "system", "name": "Arch Linux", "version": "9.1-1", "download": 2100,
                                      "bytes": 1572864})
        check("only for an app it has", list(photos) == ["flathub", "snap"])
        check("the Snap Store is asked by itself", call("SnapOffer", "(s)", "org.test.Paint") == {}
              and call("SnapOffer", "(s)", "org.test.Photos") == {"version": "4.0", "download": 700, "verified": True,
                                                                "publisher": "The Photos team", "sandboxed": False})
        error.write_text("org.freedesktop.PolicyKit1.Error.Cancelled|dismissed")
        ended(call("InstallFrom", "(ss)", "org.test.Paint", "system"), "cancelled")
        error.write_text("org.freedesktop.DBus.Error.Failed|update-first: paint needs newer lib")
        lost = ended(call("InstallFrom", "(ss)", "org.test.Paint", "system"), "failed")
        check("no password is a change of mind, and a refusal says why", lost[6] == "update-first" and lost[8] == "system")
        number = call("InstallFrom", "(ss)", "org.test.Paint", "system")
        until("it runs", lambda: job(number)[3] == "running")
        call("Cancel", "(u)", number, error="Failed")
        ended(number, "done")
        print("ok: a change of the system's packages goes on, and a cancel says so")
        done = ended(call("InstallFrom", "(ss)", "org.test.Paint", "system"), "done")
        check("an install from the packages counts its bytes", done[4:6] == (100, 100))
        rows = {row["id"]: row for row in call("Yours")}
        check("it is one of your apps, with full access", rows["org.test.Paint"]["source"] == "system"
              and rows["org.test.Paint"]["permissions"] == ["full"] and rows["org.test.Paint"]["bytes"] == 2048 and rows["org.test.Paint"]["launch"] == "paint"
              and not rows["org.test.Paint"]["mine"] and places("Paint")["system"]["here"])
        call("InstallFrom", "(ss)", "org.test.Photos", "system", error="Failed")
        done = ended(call("InstallFrom", "(ss)", "org.test.Photos", "snap"), "done")
        check("an install from the Snap Store", done[4:6] == (700, 700) and Snapd.asked[-1] == (
            "/v2/snaps/photos", {"action": "install", "classic": True}, "true"))
        both = call("RemoveSoon", "(asbu)", ["org.test.Paint", "org.test.Photos"], False, 60)
        for n in both:
            ended(n, "done")
        check("they go where they came from, and the password is the second thought", not call("Yours")
              and Snapd.asked[-1][1] == {"action": "remove"})

        # Flatpak fetches its repository under its own name. Everything else is the store's and has to say so.
        own = [(path, sent) for path, sent in HEADERS if not path.startswith("/repo/")]
        check("every request the store makes names it and its version", {"/flathub.flatpakrepo", "/shot.png"} <= {
            path for path, _ in own} and all(STORE.fullmatch(sent.get("user-agent", "")) for _, sent in own))
        check("a request says nothing else about who asks",
              all(set(sent) <= {"host", "user-agent", "accept", "accept-encoding"} for _, sent in own))
    finally:
        daemon.kill()
        if helper:
            helper.kill()
        shutil.rmtree(tmp, ignore_errors=True)
    print("PASS")


if __name__ == "__main__":
    main()
