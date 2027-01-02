#!/usr/bin/env python3
"""Exercise the real UpdateHelper1 and Update1 channel methods on a private bus.

Run as root in a disposable mount namespace with writable /etc:
  ANDROMEDA_IN_CONTAINER=1 dbus-run-session -- python3 system/tests/update_channel_bus.py arch|apt UPDATE HELPER
"""

import contextlib
import fcntl
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time

from gi.repository import Gio, GLib

UPDATE = "org.andromeda.Update1"
HELPER = "org.andromeda.UpdateHelper1"
PROPS = "org.freedesktop.DBus.Properties"
POLKIT = "org.freedesktop.PolicyKit1"
ACTION = "org.andromeda.update.set-channel"
BASE = "https://github.com/Andromeda-Desktop/desktop/releases"
EARLY, STABLE = f"{BASE}/latest/download", f"{BASE}/download/stable"
AUTHORITY = """<node><interface name="org.freedesktop.PolicyKit1.Authority">
<method name="CheckAuthorization">
 <arg type="(sa{sv})" direction="in"/><arg type="s" direction="in"/>
 <arg type="a{ss}" direction="in"/><arg type="u" direction="in"/><arg type="s" direction="in"/>
 <arg type="(bba{ss})" direction="out"/>
</method></interface></node>"""


def path(name):
    return "/" + name.replace(".", "/")


def wait_for(ready, context):
    deadline = time.monotonic() + 15
    while time.monotonic() < deadline:
        if ready():
            return
        context.iteration(False)
        time.sleep(0.01)
    raise AssertionError("timed out waiting for D-Bus or the package check")


def fixture(backend, work, early):
    def tool(name, body):
        file = work / "bin" / name
        file.write_text(f"#!/bin/sh\nset -eu\n{body}\n")
        file.chmod(0o755)

    (work / "bin").mkdir()
    hold = f'if [ -p "{work}/hold" ]; then touch "{work}/held"; read -r go < "{work}/hold"; fi'
    tool("flatpak", "exit 0")
    tool("snap", 'echo "All snaps up to date."')
    # The bus fixture tests authority, locking and source mutation. The offline
    # signed-index fixture exercises real GPG separately; no live Stable is required.
    tool("curl", f'''test "$HTTPS_PROXY" = http://example.invalid:8123
    test "$NO_PROXY" = packages.example.invalid
    test -f "{work}/published" || exit 22
    while [ "$1" != "-o" ]; do shift; done
    printf 'fixture' > "$2"''')
    tool("gpg", '''case " $* " in
      *" --decrypt "*)
        while [ "$1" != "--output" ]; do shift; done
        printf 'SHA256:\n %s 7 Packages.gz\n' "$(printf fixture | sha256sum | cut -d' ' -f1)" > "$2";;
    esac''')
    if backend == "arch":
        (work / "db").mkdir()
        conf = Path("/etc/pacman.conf")
        source = work / "andromeda.conf"
        conf.write_text(f"[options]\nDBPath = {work}/db\n[andromeda]\nSigLevel = Required\nInclude = {source}\n")
        source.write_bytes(f"# source\r\nServer = {early}\r\n".encode())
        tool("checkupdates", f'{hold}\ntouch "{work}/checked"\nexit 2')
        tool("pacman", f'printf "andromeda andromeda %s [installed: 2]\\n" "$(cat {work}/version)"')
        tool("vercmp", 'if [ "$1" -gt "$2" ]; then echo 1; else echo 0; fi')
        return source, [work / "db/db.lck"]

    source = Path("/etc/apt/sources.list.d/andromeda.list")
    # Distribution images normally already provide /etc/apt/sources.list.d.
    source.parent.mkdir(parents=True, exist_ok=True)
    source.write_bytes(f"# source\r\ndeb [signed-by=/etc/keyrings/andromeda.asc] {early} ./\r\n".encode())
    for directory in ("dpkg", "lists", "archives"):
        (work / directory).mkdir()
    tool("apt-config", f"printf \"status='{work}/dpkg/status'\\nlists='{work}/lists/'\\narchives='{work}/archives/'\\n\"")
    tool("apt-get", f'''case " $* " in
  *" update "*)
    case "$*" in *APT::Update::Error-Mode=any*) ;; *) exit 1;; esac
    {hold}
    dir=${{2#Dir::State::Lists=}}
    url=$(awk '/^deb / {{print $3; exit}}' {source})
    name=$(printf '%s' "${{url#https://}}" | tr / _)
    printf 'Package: andromeda\\nVersion: %s\\n\\n' "$(cat {work}/version)" > "$dir/${{name}}_._Packages"
    touch "{work}/checked"
    ;;
  *" dist-upgrade "*) ;;
  *) exit 1;;
esac''')
    tool("dpkg-query", 'echo "installed andromeda 2"')
    tool("dpkg", '[ "$1" = --compare-versions ] && [ "$2" -gt "$4" ]')
    return source, [work / file for file in ("dpkg/lock-frontend", "dpkg/lock", "lists/lock", "archives/lock")]


@contextlib.contextmanager
def package_lock(backend, lock):
    if backend == "arch":
        lock.touch(exist_ok=False)
        try:
            yield
            assert lock.exists(), "the helper removed another package manager's lock"
        finally:
            lock.unlink()
    else:
        with lock.open("a+") as file:
            fcntl.lockf(file, fcntl.LOCK_EX | fcntl.LOCK_NB)
            yield


def exercise(backend, update_bin, helper_bin, work):
    early, stable = (EARLY, STABLE) if backend == "arch" else (f"{BASE}/download/debian", f"{BASE}/download/stable-debian")
    source, locks = fixture(backend, work, early)
    original = source.read_bytes()
    (work / "version").write_text("1\n")
    bus = Gio.bus_get_sync(Gio.BusType.SESSION)
    node = Gio.DBusNodeInfo.new_for_xml(AUTHORITY)
    authorized = False
    subjects = []

    def authorize(_conn, sender, _path, _iface, _method, params, invocation):
        (kind, identity), action, _, flags, _ = params.unpack()
        subjects.append((kind, identity["name"], action, flags, sender))
        invocation.return_value(GLib.Variant("((bba{ss}))", ((authorized, False, {}),)))

    bus.register_object(path(POLKIT) + "/Authority", node.interfaces[0], authorize, None, None)
    Gio.bus_own_name_on_connection(bus, POLKIT, Gio.BusNameOwnerFlags.NONE, None, None)
    context = GLib.MainContext.default()
    env = dict(os.environ, PATH=f"{work}/bin:{os.environ['PATH']}", STATE_DIRECTORY=str(work / "root-state"),
               XDG_CACHE_HOME=str(work / "cache"), XDG_STATE_HOME=str(work / "state"),
               DBUS_SYSTEM_BUS_ADDRESS=os.environ["DBUS_SESSION_BUS_ADDRESS"],
               ANDROMEDA_UPDATE_FEED="http://127.0.0.1:1/",
               HTTPS_PROXY="http://example.invalid:8123", NO_PROXY="packages.example.invalid")

    def call(name, method, *args, iface=None):
        answer = []

        def done(conn, result):
            try:
                answer.append(conn.call_finish(result).unpack())
            except GLib.Error as error:
                answer.append(error)

        form = GLib.Variant("(" + "s" * len(args) + ")", args) if args else None
        bus.call(name, path(name), iface or name, method, form, None, Gio.DBusCallFlags.NO_AUTO_START, 5000, None, done)
        wait_for(lambda: answer, context)
        if isinstance(answer[0], GLib.Error):
            raise answer[0]
        return answer[0][0] if answer[0] else None

    def prop(name):
        return call(UPDATE, "Get", UPDATE, name, iface=PROPS)

    def fails(name, channel, error_name, message):
        try:
            call(name, "SetChannel", channel)
        except GLib.Error as error:
            assert Gio.DBusError.get_remote_error(error) == f"org.freedesktop.DBus.Error.{error_name}", error
            assert message in error.message, error
        else:
            raise AssertionError(f"{name} accepted {channel}")

    children = []
    try:
        for name, binary in [(HELPER, helper_bin), (UPDATE, update_bin)]:
            children.append(subprocess.Popen([binary], env=env))
            def owns_name():
                return bus.call_sync("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "NameHasOwner",
                                     GLib.Variant("(s)", (name,)), None, Gio.DBusCallFlags.NONE, 5000, None).unpack()[0]
            wait_for(owns_name, context)

        assert prop("Channel") == "early"
        fails(UPDATE, "other", "InvalidArgs", "early or stable")
        assert not subjects
        fails(HELPER, "stable", "AccessDenied", ACTION)
        assert subjects[-1][:4] == ("system-bus-name", bus.get_unique_name(), ACTION, 1), subjects
        fails(UPDATE, "stable", "AccessDenied", ACTION)
        assert subjects[-1][0] == "system-bus-name" and subjects[-1][1] != bus.get_unique_name(), subjects
        assert source.read_bytes() == original and prop("Channel") == "early"

        authorized = True
        for lock in locks:
            with package_lock(backend, lock):
                fails(HELPER, "stable", "Failed", "unable to lock database")
                assert source.read_bytes() == original and prop("Channel") == "early"

        fails(HELPER, "stable", "Failed", "update source unchanged")
        assert source.read_bytes() == original and prop("Channel") == "early"
        (work / "published").touch()

        gate = work / "hold"
        os.mkfifo(gate)
        call(UPDATE, "Check")
        wait_for(lambda: (work / "held").is_file(), context)
        with gate.open("w") as unblock:
            gate.unlink()
            try:
                call(HELPER, "SetChannel", "stable")
                assert prop("Channel") == "stable" and prop("Checking")
                assert source.read_bytes() == original.replace(early.encode(), stable.encode())
            finally:
                unblock.write("go\n")
        wait_for(lambda: prop("WaitingForStable") and not prop("Checking"), context)
        assert (work / "checked").is_file()

        (work / "version").write_text("2\n")
        call(UPDATE, "Check")
        wait_for(lambda: not prop("Checking"), context)
        assert not prop("WaitingForStable")
        call(UPDATE, "SetChannel", "early")
        assert prop("Channel") == "early" and source.read_bytes() == original

        own = original.replace(early.encode(), b"https://mirror.example/andromeda")
        source.write_bytes(own)
        assert prop("Channel") == "other"
        fails(UPDATE, "stable", "Failed", "not managed")
        assert source.read_bytes() == own
    finally:
        for child in reversed(children):
            child.terminate()
            child.wait(timeout=15)


if __name__ == "__main__":
    if os.environ.get("ANDROMEDA_IN_CONTAINER") != "1" or os.geteuid() != 0:
        sys.exit("run it as root in a disposable mount namespace, with ANDROMEDA_IN_CONTAINER=1")
    with tempfile.TemporaryDirectory() as directory:
        exercise(*sys.argv[1:], Path(directory))
    print(f"PASS: {sys.argv[1]} UpdateHelper1 and Update1 channels")
