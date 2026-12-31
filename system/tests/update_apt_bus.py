#!/usr/bin/env python3
"""andromeda-update (built for apt) over a private bus with the real apt and two small signed repositories: an update of
each is listed; a repository whose list no longer fits its signature, or that is gone, is a failure that names it, and
the other one's updates are listed all the same. It changes the machine's apt sources, so run it as root in a container only:
  ANDROMEDA_IN_CONTAINER=1 dbus-run-session -- python3 system/tests/update_apt_bus.py [binary]"""
import hashlib
import http.server
import os
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

from gi.repository import Gio, GLib

ROOT = Path(__file__).resolve().parent.parent
BIN = sys.argv[1] if len(sys.argv) > 1 else str(ROOT / "target/debug/andromeda-update")
NAME, PATH = "org.andromeda.Update1", "/org/andromeda/Update1"
if os.environ.get("ANDROMEDA_IN_CONTAINER") != "1" or os.geteuid() != 0:
    sys.exit("run it as root in a container, with ANDROMEDA_IN_CONTAINER=1")

tmp = Path(tempfile.mkdtemp())
tmp.chmod(0o755)
gnupg = tmp / "gnupg"
gnupg.mkdir(0o700)
os.environ["GNUPGHOME"] = str(gnupg)


def run(*cmd, **kwargs):
    return subprocess.run([str(c) for c in cmd], check=True, capture_output=True, text=True, **kwargs).stdout


def sign(repo, names):
    """The list of `names`, each a version above every installed one, and its signature."""
    time.sleep(1.1)  # apt asks for what changed since, in seconds
    fields = "Architecture: all\nMaintainer: t\nDescription: t\nSize: 1\nSHA256: " + "0" * 64
    text = "".join(f"Package: {n}\nVersion: 999:1\nFilename: ./{n}.deb\n{fields}\n\n" for n in names)
    (repo / "Packages").write_text(text)
    digest = hashlib.sha256(text.encode()).hexdigest()
    date = time.strftime("%a, %d %b %Y %H:%M:%S UTC", time.gmtime())
    (repo / "Release").write_text(f"Date: {date}\nSHA256:\n {digest} {len(text)} Packages\n")
    run("gpg", "--batch", "--yes", "--clearsign", "-o", repo / "InRelease", repo / "Release")


run("gpg", "--batch", "--passphrase", "", "--quick-gen-key", "test", "ed25519", "sign")
(tmp / "key.asc").write_text(run("gpg", "--armor", "--export"))
server = http.server.ThreadingHTTPServer(
    ("127.0.0.1", 0), type("Quiet", (http.server.SimpleHTTPRequestHandler,), {
        "__init__": lambda self, *a, **k: http.server.SimpleHTTPRequestHandler.__init__(self, *a, directory=str(tmp), **k),
        "log_message": lambda *_: None}))
threading.Thread(target=server.serve_forever, daemon=True).start()
lists = Path("/etc/apt/sources.list.d")
aside = [file for file in [Path("/etc/apt/sources.list"), *lists.glob("*")] if file.is_file()]
for file in aside:
    file.rename(tmp / f"aside-{file.name}")
address = f"http://127.0.0.1:{server.server_port}"
for repo, names in (("one", ["bash"]), ("two", ["coreutils"])):
    (tmp / repo).mkdir()
    sign(tmp / repo, names)
    (lists / f"{repo}.list").write_text(f"deb [signed-by={tmp}/key.asc] {address}/{repo} ./\n")

bus = Gio.bus_get_sync(Gio.BusType.SESSION)
log = tmp / "log"
env = dict(os.environ, XDG_CACHE_HOME=str(tmp / "cache"), XDG_STATE_HOME=str(tmp / "state"), no_proxy="127.0.0.1",
           DBUS_SYSTEM_BUS_ADDRESS=os.environ["DBUS_SESSION_BUS_ADDRESS"], ANDROMEDA_UPDATE_FEED=f"{address}/none")
daemon = subprocess.Popen([BIN], env=env, stderr=log.open("w"))


def call(path, method, *args):
    form = GLib.Variant("(" + "s" * len(args) + ")", args) if args else None
    answer = bus.call_sync(NAME, PATH, path, method, form, None, Gio.DBusCallFlags.NO_AUTO_START, 60_000, None).unpack()
    return answer[0] if answer else None


def prop(name):
    return call("org.freedesktop.DBus.Properties", "Get", NAME, name)


def check(what, names, failed):
    call(NAME, "Check")
    while prop("Checking"):
        time.sleep(0.05)
    rows = sorted(row[1] for row in prop("Updates"))
    system = next(row for row in prop("Sources") if row[0] == "system")
    if rows != names or (system[1] == "failed") != bool(failed) or (failed or "") not in system[4]:
        print(f"FAIL: {what}: {rows} {system}\n{log.read_text()}")
        sys.exit(1)
    print(f"ok: {what}")


try:
    for _ in range(100):
        try:
            prop("Checking")
            break
        except GLib.Error:
            time.sleep(0.1)
    check("both have an update", ["bash", "coreutils"], None)
    good = (tmp / "two/InRelease").read_text()
    sign(tmp / "one", ["bash", "grep"])
    (tmp / "two/InRelease").write_text(good.replace("Date: ", "Date:  "))
    check("a list that does not fit its signature is a failure", ["bash", "coreutils", "grep"], "/two")
    (tmp / "two/InRelease").unlink()
    (tmp / "two/Release").unlink()
    check("and so is one that is gone", ["bash", "coreutils", "grep"], "/two")
    sign(tmp / "two", ["coreutils"])
    check("until it is back", ["bash", "coreutils", "grep"], None)
    print("PASS")
finally:
    daemon.terminate()
    server.shutdown()
    for repo in ("one", "two"):
        (lists / f"{repo}.list").unlink()
    for file in aside:
        (tmp / f"aside-{file.name}").rename(file)
