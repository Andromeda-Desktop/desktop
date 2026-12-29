#!/usr/bin/env python3
"""One app of the distribution through andromeda-update-helper, over a private bus with a small repository of its own and
the real apt or pacman: install with what it needs, the size, removals that something else forbids, a dismissed password,
a missing file, an app the catalogue does not have. polkit and logind are stand-ins.

apt changes the packages of the machine and pacman its /etc/pacman.conf, so run it as root in a container only:
  ANDROMEDA_IN_CONTAINER=1 dbus-run-session -- python3 system/tests/apps_bus.py apt|arch [binary]"""
import http.server
import os
import shutil
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

from gi.repository import Gio, GLib

ROOT = Path(__file__).resolve().parent.parent
KIND = sys.argv[1]
BIN = sys.argv[2] if len(sys.argv) > 2 else str(ROOT / "target/debug/andromeda-update-helper")
NAME, PATH, IFACE = "org.andromeda.UpdateHelper1", "/org/andromeda/UpdateHelper1/Apps", "org.andromeda.UpdateHelper1.Apps"
FILLER = 3_000_000
if os.environ.get("ANDROMEDA_IN_CONTAINER") != "1" or os.geteuid() != 0:
    sys.exit("run it as root in a container, with ANDROMEDA_IN_CONTAINER=1")

tmp = Path(tempfile.mkdtemp())
repo = tmp / "repo"
repo.mkdir()
prompts, refuse = [], set()


def run(*cmd, **kwargs):
    done = subprocess.run([str(c) for c in cmd], capture_output=True, text=True, check=False, **kwargs)
    if done.returncode != 0:
        sys.exit(f"{cmd}: {done.stdout}{done.stderr}")
    return done.stdout


def filler():
    return os.urandom(FILLER)  # so that a download has a size


# (name, version, needs, conflicts)
PACKAGES = [("fx-lib", "1.0", [], []), ("fx-app", "1.0", ["fx-lib"], []), ("fx-user", "1.0", ["fx-app"], []),
            ("fx-base", "1.0", [], []), ("fx-rival", "1.0", [], ["fx-base"]), ("fx-lost", "1.0", [], [])]


def make_deb(name, version, needs, conflicts):
    root = tmp / "deb" / name
    (root / "DEBIAN").mkdir(parents=True)
    (root / "usr/share/fx").mkdir(parents=True)
    (root / "usr/share/fx" / name).write_bytes(filler())
    text = f"Package: {name}\nVersion: {version}\nArchitecture: all\nMaintainer: t <t@t>\nDescription: fixture\n"
    text += f"Depends: {', '.join(needs)}\n" if needs else ""
    text += f"Conflicts: {', '.join(conflicts)}\n" if conflicts else ""
    (root / "DEBIAN/control").write_text(text)
    run("dpkg-deb", "-b", root, repo / f"{name}_{version}_all.deb")


def make_pkg(name, version, needs, conflicts):
    root = tmp / "pkg" / name
    (root / "usr/share/fx").mkdir(parents=True)
    (root / "usr/share/fx" / name).write_bytes(filler())
    text = f"pkgname = {name}\npkgver = {version}-1\npkgdesc = fixture\nbuilddate = 1\nsize = {FILLER}\narch = any\n"
    text += "".join(f"depend = {n}\n" for n in needs) + "".join(f"conflict = {c}\n" for c in conflicts)
    (root / ".PKGINFO").write_text(text)
    file = repo / f"{name}-{version}-1-any.pkg.tar.zst"
    run("bsdtar", "--zstd", "-cf", file, ".PKGINFO", "usr", cwd=root)
    run("repo-add", repo / "fx.db.tar.gz", file)


class Quiet(http.server.SimpleHTTPRequestHandler):
    def __init__(self, *args, **kwargs):
        super().__init__(*args, directory=str(repo), **kwargs)

    def do_GET(self):
        if "fx-app" in self.path:
            fetching.set()
            time.sleep(1)  # time for a second call
        super().do_GET()

    def log_message(self, *_):
        pass


fetching = threading.Event()
server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Quiet)
threading.Thread(target=server.serve_forever, daemon=True).start()
address = f"http://127.0.0.1:{server.server_port}"
# A catalogue file as each distribution has it. fx-tool is no app, so the store cannot name it.
IDS = {name: f"org.test.{name[3:].title()}" for name, *_ in PACKAGES}
put_back = []


def put(path, text):
    """A file of the machine for the time of the test."""
    path = Path(path)
    before = path.read_bytes() if path.exists() else None
    put_back.append((path, before))
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text)


if KIND == "apt":
    for package in PACKAGES:
        make_deb(*package)
    (repo / "Packages").write_text(run("dpkg-scanpackages", ".", "/dev/null", cwd=repo))
    put("/etc/apt/sources.list.d/fx.list", f"deb [trusted=yes] {address} ./\n")
    rows = "".join(f"---\nType: desktop-application\nID: {IDS[p]}\nPackage: {p}\n" for p in IDS)
    put("/var/lib/swcatalog/yaml/fx.yml", rows)
    run("apt-get", "-qq", "update")

    def here(name):
        done = subprocess.run(["dpkg-query", "-W", "-f=${db:Status-Status}", name], capture_output=True, text=True, check=False)
        return done.stdout == "installed"

    def prepare(*names):
        run("apt-get", "install", "-y", "-qq", *names)
else:
    for package in PACKAGES:
        make_pkg(*package)
    arch = tmp / "arch"
    for part in ("var/lib/pacman", "var/cache/pacman/pkg", "etc"):
        (arch / part).mkdir(parents=True)
    put("/etc/pacman.conf", f"""[options]
RootDir = {arch}
DBPath = {arch}/var/lib/pacman
CacheDir = {arch}/var/cache/pacman/pkg
LogFile = {arch}/pacman.log
Architecture = auto
SigLevel = Never
[fx]
Server = {address}
""")
    rows = "".join(f'<component type="desktop-application"><id>{IDS[p]}</id><pkgname>{p}</pkgname></component>' for p in IDS)
    put("/usr/share/swcatalog/xml/fx.xml", f'<components version="0.16">{rows}</components>')
    run("pacman", "-Sy")

    def here(name):
        return subprocess.run(["pacman", "-Q", name], capture_output=True, check=False).returncode == 0

    def prepare(*names):
        run("pacman", "-S", "--noconfirm", *names)

bus = Gio.bus_get_sync(Gio.BusType.SESSION)


def serve(name, path, xml, answer):
    node = Gio.DBusNodeInfo.new_for_xml(xml)
    bus.register_object(path, node.interfaces[0], lambda *a: answer(a[5], a[6]), None, None)
    Gio.bus_own_name_on_connection(bus, name, Gio.BusNameOwnerFlags.NONE, None, None)


def polkit(params, call):
    _subject, action, details, _flags, _id = params.unpack()
    prompts.append((action, details.get("polkit.message", "")))
    dismissed = {"polkit.dismissed": "true"} if action in refuse else {}
    call.return_value(GLib.Variant("((bba{ss}))", ((action not in refuse, False, dismissed),)))


def login(_params, call):
    read, _write = os.pipe()
    fds = Gio.UnixFDList.new_from_array([read])
    call.return_value_with_unix_fd_list(GLib.Variant("(h)", (0,)), fds)


serve("org.freedesktop.PolicyKit1", "/org/freedesktop/PolicyKit1/Authority",
      """<node><interface name="org.freedesktop.PolicyKit1.Authority"><method name="CheckAuthorization">
      <arg type="(sa{sv})" direction="in"/><arg type="s" direction="in"/><arg type="a{ss}" direction="in"/>
      <arg type="u" direction="in"/><arg type="s" direction="in"/><arg type="(bba{ss})" direction="out"/></method>
      </interface></node>""", polkit)
serve("org.freedesktop.login1", "/org/freedesktop/login1",
      """<node><interface name="org.freedesktop.login1.Manager"><method name="Inhibit"><arg type="s" direction="in"/>
      <arg type="s" direction="in"/><arg type="s" direction="in"/><arg type="s" direction="in"/>
      <arg type="h" direction="out"/></method></interface></node>""", login)

UPDATE = NAME, "/org/andromeda/UpdateHelper1", NAME
previews = []


def previews_all_day():
    """Another person at the screen, who asks for a preview again as soon as one is there or refused."""
    their = Gio.DBusConnection.new_for_address_sync(
        os.environ["DBUS_SESSION_BUS_ADDRESS"],
        Gio.DBusConnectionFlags.AUTHENTICATION_CLIENT | Gio.DBusConnectionFlags.MESSAGE_BUS_CONNECTION, None, None)
    while True:
        try:
            their.call_sync(*UPDATE, "Upgrade", GLib.Variant("(b)", (True,)), None, 0, 5000, None)
            previews.append("")
        except GLib.Error as e:
            previews.append(e.message)
        time.sleep(0.002)


log = tmp / "helper.log"
state = tmp / "state"
state.mkdir()
env = dict(os.environ, DBUS_SYSTEM_BUS_ADDRESS=os.environ["DBUS_SESSION_BUS_ADDRESS"], STATE_DIRECTORY=str(state),
           RUST_LOG="debug", no_proxy="127.0.0.1", NO_PROXY="127.0.0.1")
helper = subprocess.Popen([BIN], env=env, stderr=log.open("w"))
ctx = GLib.MainContext.default()
sizes = []
bus.signal_subscribe(NAME, IFACE, "Progress", PATH, None, Gio.DBusSignalFlags.NONE,
                     lambda *a: sizes.append(a[5].unpack()))


heard = []
bus.signal_subscribe(NAME, NAME, "Finished", UPDATE[1], None, Gio.DBusSignalFlags.NONE, lambda *a: heard.append(a[5].unpack()))


def start(method, name):
    """Calls `method` for an app; the list gets "" or what went wrong."""
    answer = []

    def done(source, result):
        try:
            source.call_finish(result)
            answer.append("")
        except GLib.Error as e:
            answer.append(e.message)

    bus.call(NAME, PATH, IFACE, method, GLib.Variant("(s)", (IDS.get(name, name),)), None,
             Gio.DBusCallFlags.NO_AUTO_START, 120_000, None, done)
    return answer


def wait(answer):
    until = time.monotonic() + 120
    while not answer and time.monotonic() < until:
        ctx.iteration(False)
        time.sleep(0.005)
    return answer[0] if answer else "no answer"


def call(method, name):
    return wait(start(method, name))


def check(what, ok, more=""):
    if not ok:
        print(f"FAIL: {what} {more}\n{log.read_text()}")
        sys.exit(1)
    print(f"ok: {what}")


try:
    for _ in range(100):
        if Gio.DBusConnection.call_sync(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
                                        "NameHasOwner", GLib.Variant("(s)", (NAME,)), None, 0, 5000, None).unpack()[0]:
            break
        time.sleep(0.1)

    answer = call("Install", "fx-tool")
    check("only an app of the catalogue can be named", ": gone: " in answer and not prompts, answer)
    refuse.add("org.andromeda.store.install")
    answer = call("Install", "fx-app")
    check("a dismissed password changes nothing", "PolicyKit1.Error.Cancelled" in answer and not here("fx-app"), answer)
    check("the password question names the package", prompts[-1][1] == "Authentication is required to install fx-app")
    refuse.clear()

    first = start("Install", "fx-app")
    while not fetching.is_set() and not first:
        ctx.iteration(False)
        time.sleep(0.005)
    asked = len(prompts)
    answer = call("Install", "fx-lost")
    check("one change at a time, and no password for nothing", ": busy: " in answer and len(prompts) == asked, answer)
    answer = wait(first)
    check("the first one ends well", answer == "", answer)
    check("the second one can be asked for again", call("Install", "fx-lost") == "" and here("fx-lost"))
    check("an install brings what the app needs", here("fx-app") and here("fx-lib"))
    totals = {total for _id, _done, total in sizes if _id == IDS["fx-app"]}
    check("the size counts what comes along", any(2 * FILLER < t < 2 * FILLER + 200_000 for t in totals), sizes[-4:])
    check("nothing is left to repair", not (state / "interrupted").exists())
    asked = len(prompts)
    check("what is here is done at once", call("Install", "fx-app") == "" and len(prompts) == asked + 1)

    prepare("fx-user", "fx-base")
    answer = call("Remove", "fx-app")
    check("what other software needs stays", ": needed: " in answer and "fx-user" in answer and here("fx-app"), answer)
    answer = call("Install", "fx-rival")
    check("an install never removes anything", ": conflict: " in answer and here("fx-base"), answer)
    check("a removal", call("Remove", "fx-user") == "" and not here("fx-user"))
    check("and the one it needed", call("Remove", "fx-app") == "" and not here("fx-app"))
    if KIND == "arch":
        check("what only the app needed goes too", not here("fx-lib"))

    check("the last one goes", call("Remove", "fx-lost") == "" and not here("fx-lost"))
    for file in [*repo.glob("fx-lost*"), *Path("/var/cache/apt/archives").glob("fx-*"), *tmp.glob("arch/var/cache/pacman/pkg/*")]:
        file.unlink()
    answer = call("Install", "fx-lost")
    check("a file that cannot be fetched", ": network: " in answer and not here("fx-lost"), answer)
    check("a failed install is not tried again later", not (state / "interrupted").exists())

    threading.Thread(target=previews_all_day, daemon=True).start()
    until = time.monotonic() + 60
    while previews.count("") < 5 and time.monotonic() < until:
        ctx.iteration(False)
        time.sleep(0.005)
    check("previews run", previews.count("") >= 5, previews[-3:])
    answers = [call(method, "fx-app") for method in ("Install", "Remove") * 3]
    check("previews keep no change out", answers == [""] * 6 and not here("fx-app"), answers)
    check("and nobody else hears of them", not heard, heard)
    print("PASS")
finally:
    helper.terminate()
    helper.wait()
    if KIND == "apt":
        subprocess.run(["apt-get", "purge", "-y", "-qq", *IDS], capture_output=True, check=False)
    for path, before in put_back:
        path.write_bytes(before) if before is not None else path.unlink()
    server.shutdown()
    shutil.rmtree(tmp)
