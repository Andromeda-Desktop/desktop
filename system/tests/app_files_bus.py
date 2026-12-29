#!/usr/bin/env python3
"""Downloaded Debian packages, AppImages and Android apps through andromeda-store and andromeda-update-helper, over a
private bus, with the real apt and dpkg and a small repository of its own: what a file is, what an install would do, an
install with what it needs, a dismissed password, a cancelled download, a script that fails, a removal that leaves nothing.
polkit, logind, systemd-run and droiduin are stand-ins; with DROIDUIN set to the real one, it is asked about the APKs in the
folder APKS.

It changes the packages of the machine, so run it as root in a container only:
  ANDROMEDA_IN_CONTAINER=1 dbus-run-session -- python3 system/tests/app_files_bus.py apt|other [folder of the binaries]
"other": a system without apt. Needs mksquashfs. "android" in their place: only the Android apps, which change nothing of
the machine, so anywhere and as anybody."""
import http.server
import io
import os
import shutil
import subprocess
import sys
import tarfile
import tempfile
import threading
import time
import zipfile
from pathlib import Path

from gi.repository import Gio, GLib

ROOT = Path(__file__).resolve().parent.parent
APT, ANDROID = sys.argv[1] == "apt", sys.argv[1] == "android"
BIN = Path(sys.argv[2]) if len(sys.argv) > 2 else ROOT / "target/debug"
if not ANDROID and (os.environ.get("ANDROMEDA_IN_CONTAINER") != "1" or os.geteuid() != 0):
    sys.exit("run it as root in a container, with ANDROMEDA_IN_CONTAINER=1")
STORE, PATH = "org.andromeda.Store1", "/org/andromeda/Store1"
FILLER = 3_000_000
PNG = bytes.fromhex("89504e470d0a1a0a0000000d49484452000000010000000108060000001f15c4890000000d4944415478da63fccfc0f01f0005"
                    "0001ff89993d1d0000000049454e44ae426082")

tmp = Path(tempfile.mkdtemp())
repo, files, home = tmp / "repo", tmp / "Downloads", tmp / "home"
for folder in (repo, files, home):
    folder.mkdir()


def tar(entries):
    """A tar.gz of {path: (bytes, mode)}, with its folders."""
    out, seen = io.BytesIO(), set()
    with tarfile.open(fileobj=out, mode="w:gz") as archive:
        for path, (data, mode) in entries.items():
            for parent in reversed(Path(path).parents[:-1]):
                if parent not in seen:
                    seen.add(parent)
                    folder = tarfile.TarInfo(f"./{parent}")
                    folder.type, folder.mode = tarfile.DIRTYPE, 0o755
                    archive.addfile(folder)
            info = tarfile.TarInfo(f"./{path}")
            info.size, info.mode = len(data), mode
            archive.addfile(info, io.BytesIO(data))
    return out.getvalue()


def deb(target, name, version, fields="", content=None, scripts=None, arch="all"):
    content = content if content is not None else {f"usr/share/fl/{name}": (os.urandom(FILLER), 0o644)}
    control = f"Package: {name}\nVersion: {version}\nArchitecture: {arch}\nMaintainer: Ada Maker <ada@example.org>\n"
    control += f"Installed-Size: 4000\n{fields}Description: {name} for the test\n"
    about = {"control": (control.encode(), 0o644)}
    if any(path.startswith("etc/") for path in content):
        about["conffiles"] = ("".join(f"/{p}\n" for p in content if p.startswith("etc/")).encode(), 0o644)
    about |= {script: (f"#!/bin/sh\n{text}\n".encode(), 0o755) for script, text in (scripts or {}).items()}
    out = b"!<arch>\n"
    for member, data in (("debian-binary", b"2.0\n"), ("control.tar.gz", tar(about)), ("data.tar.gz", tar(content))):
        out += f"{member:<16}{0:<12}{0:<6}{0:<6}{100644:<8}{len(data):<10}`\n".encode() + data + b"\n" * (len(data) % 2)
    target.write_bytes(out)
    return target


SOURCE = "/etc/apt/sources.list.d/fl-notes.list"
ENTRY = ("[Desktop Entry]\nType=Application\nName=Fine Notes\nName[de]=Feine Notizen\nComment=Write things down\n"
         "Exec=/usr/bin/fl-notes %U\nIcon=fl-notes\n")


def notes(version, file, fields="Depends: fl-lib\n", **scripts):
    """An app as makers pack one: a launcher entry, an icon, settings, and a script that adds its own source."""
    content = {"usr/bin/fl-notes": (f"#!/bin/sh\necho {version}\n".encode(), 0o755), "etc/fl-notes.conf": (b"a=1\n", 0o644),
               "usr/share/applications/fl-notes.desktop": (ENTRY.encode(), 0o644),
               "usr/share/icons/hicolor/256x256/apps/fl-notes.png": (PNG, 0o644)}
    post = f"echo '# deb https://example.org stable main' > {SOURCE}"
    return deb(files / file, "fl-notes", version, fields, content, {"postinst": post} | scripts)


def appimage(file, version, old_runtime=True, name="Fine Paint"):
    """A runtime that only has a header, in front of the real file system: enough for what is unpacked."""
    root = tmp / f"image-{file}"
    root.mkdir()
    (root / "AppRun").write_text(f"#!/bin/sh\necho \"{version} $APPDIR $*\" >> \"$FL_LOG\"\nsleep \"${{FL_SLEEP:-0}}\"\n")
    (root / "AppRun").chmod(0o755)
    (root / "org.test.FinePaint.desktop").write_text(
        f"[Desktop Entry]\nType=Application\nName={name}\nComment=Paint things\nExec=AppRun --calm %U\nIcon=paint\n"
        f"X-AppImage-Version={version}\n")
    (root / "paint.png").write_bytes(PNG)
    (root / "filler").write_bytes(os.urandom(FILLER))
    squash = tmp / f"{file}.squash"
    subprocess.run(["mksquashfs", str(root), str(squash), "-comp", "gzip", "-quiet", "-no-progress", "-all-root"], check=True,
                   stdout=subprocess.DEVNULL)
    word = b"libfuse.so.2\0" if old_runtime else b""
    header = bytearray(b"\x7fELF\x02\x01\x01\0AI\x02" + bytes(5))
    header += (2).to_bytes(2, "little") + (0x3E).to_bytes(2, "little") + (1).to_bytes(4, "little") + bytes(8) + bytes(8)
    # Section headers at the end of the runtime: their place, size and number tell where the file system begins.
    end = 4096
    header += (end - 64).to_bytes(8, "little") + bytes(4) + (64).to_bytes(2, "little") + bytes(4) + (64).to_bytes(2, "little")
    header += (1).to_bytes(2, "little") + bytes(2)
    runtime = bytes(header) + word
    (files / file).write_bytes(runtime + bytes(end - len(runtime)) + squash.read_bytes())
    return files / file


# Stands in for droiduin, as its docs/install-window.md tells: an app's manifest here is what it would say about the app.
RUNNER = r"""#!/usr/bin/env python3
import json, os, sys, time, zipfile
from pathlib import Path

home = Path(os.environ["FL_ANDROID"])
data = Path(os.environ["XDG_DATA_HOME"])
apps = json.loads((home / "apps").read_text()) if (home / "apps").exists() else {}
command, *args = sys.argv[1:]
with (home / "calls").open("a") as calls:
    calls.write(" ".join([command, *(a if a.startswith("--") or "/" not in a else Path(a).name for a in args)]) + "\n")


def leave(why):
    sys.exit(f"W/droiduin: something else\ndroiduin: {why}")


def entry(package):
    return data / "applications" / f"droiduin-{package}.desktop"


def read(file):
    file = Path(file)
    bundle = file.suffix in (".apks", ".apkm", ".xapk")
    with zipfile.ZipFile(file) as archive:
        if bundle != ("base.apk" in archive.namelist()):
            leave(f"{file}: a bundle by its name only")
        inner = archive.open("base.apk") if bundle else file
        with zipfile.ZipFile(inner) as app:
            text = app.read("AndroidManifest.xml").decode()
    return text, dict(line.split(" ", 1) for line in text.splitlines())


if command == "inspect":
    text, about = read(args[-1])
    if "unreadable" in about:
        leave(f"{args[-1]}: {about['unreadable']}")
    if here := apps.get(about["package"]):
        text += f"installed-version-code {here['code']}\ninstalled-version-name {here['version']}\n"
        if here["maker"] != about.get("maker"):
            text += "signers-differ yes\n"
    if "picture" in about:
        Path(args[1]).write_bytes(bytes.fromhex(about["picture"]))
        text += f"icon {args[1]}\n"
    print(text, end="")
elif command == "install":
    text, about = read(args[-1])
    here = apps.get(about["package"])
    if "fails" in about:
        leave(f"{args[-1]}: {about['fails']}")
    if about.get("signature", "").startswith("broken") and "--as-unsigned" not in args:
        leave("signatures don't verify")
    if here and here["maker"] != about.get("maker") and "--replace-signers" not in args:
        leave("other signers")
    while (home / "wait").exists():
        time.sleep(0.02)
    apps[about["package"]] = {"version": about["version-name"], "code": about["version-code"], "name": about["label"],
                              "maker": about.get("maker")}
    if about["launchable"] == "yes":
        entry(about["package"]).parent.mkdir(parents=True, exist_ok=True)
        entry(about["package"]).write_text(f"[Desktop Entry]\nType=Application\nName={about['label']}\nExec=true\n")
        icon = data / "icons/hicolor/192x192/apps" / f"droiduin-{about['package']}.png"
        icon.parent.mkdir(parents=True, exist_ok=True)
        icon.write_bytes(b"icon")
elif command == "uninstall":
    apps.pop(args[-1])
    entry(args[-1]).unlink(missing_ok=True)
elif command == "list":
    for package, app in apps.items():
        print(f"{package}\t{app['version']} ({app['code']})\t{app['name']}")
elif command == "settings":
    print(json.dumps({"apps": [{"package": p, "app_bytes": 5000, "data_bytes": 700} for p in apps]}))
if command in ("install", "uninstall"):
    (home / "apps").write_text(json.dumps(apps))
"""


def apk(file, version="1.0", code=10, bundle=False, **about):
    about = {"package": "org.test.fine_notes", "version-code": code, "version-name": version, "label": "Fine Notes",
             "launchable": "yes", "native-code": "none", "maker": "ada"} | {k.replace("_", "-"): v for k, v in about.items()}
    inner = io.BytesIO()
    with zipfile.ZipFile(inner, "w") as archive:
        archive.writestr("classes.dex", os.urandom(1000))
        archive.writestr("AndroidManifest.xml", "".join(f"{key} {value}\n" for key, value in about.items()))
    if bundle:
        with zipfile.ZipFile(files / file, "w") as archive:
            archive.writestr("info.json", "{}")
            archive.writestr("base.apk", inner.getvalue())
            archive.writestr("split_config.en.apk", b"")
    else:
        (files / file).write_bytes(inner.getvalue())
    return files / file


class Quiet(http.server.SimpleHTTPRequestHandler):
    slow = False

    def __init__(self, *args, **kwargs):
        super().__init__(*args, directory=str(repo), **kwargs)

    def copyfile(self, source, out):
        while chunk := source.read(65536):
            try:
                out.write(chunk)
            except (BrokenPipeError, ConnectionResetError):
                return
            time.sleep(0.1 * Quiet.slow)

    def log_message(self, *_):
        pass


def here(name):
    form = "-f=${db:Status-Status} ${Version}"
    done = subprocess.run(["dpkg-query", "-W", form, name], capture_output=True, text=True, check=False).stdout
    return done.removeprefix("installed ") if done.startswith("installed ") else done and "left: " + done


def packages():
    """Everything dpkg knows, with its state."""
    form = "-f=${Package} ${Version} ${db:Status-Status}\n"
    return subprocess.run(["dpkg-query", "-W", form], capture_output=True, text=True, check=True).stdout


def manual():
    return subprocess.run(["apt-mark", "showmanual"], capture_output=True, text=True, check=True).stdout


server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Quiet)
threading.Thread(target=server.serve_forever, daemon=True).start()
LIST = Path("/etc/apt/sources.list.d/fl-test.list")
# The machine's own sources wait aside: the helper reads all of them again, over the network.
aside = [file for file in [Path("/etc/apt/sources.list"), *LIST.parent.glob("*")] if APT and file.is_file()]
for file in aside:
    file.rename(tmp / f"aside-{file.name}")
if APT:
    for name in ("fl-lib", "fl-base", "fl-old"):
        deb(repo / f"{name}_1.0_all.deb", name, "1.0")
    deb(repo / "fl-stays_1.0_all.deb", "fl-stays", "1.0", scripts={"prerm": "exit 1"})
    listing = ""
    for file in sorted(repo.glob("*.deb")):
        control = subprocess.run(["dpkg-deb", "-f", str(file)], capture_output=True, text=True, check=True).stdout
        digest = subprocess.run(["sha256sum", str(file)], capture_output=True, text=True, check=True).stdout.split()[0]
        listing += f"{control.strip()}\nFilename: ./{file.name}\nSize: {file.stat().st_size}\nSHA256: {digest}\n\n"
    (repo / "Packages").write_text(listing)
    LIST.write_text(f"deb [trusted=yes] http://127.0.0.1:{server.server_port} ./\n")
    subprocess.run(["apt-get", "-qq", "update"], check=False, capture_output=True)
    subprocess.run(["apt-get", "install", "-y", "-qq", "fl-base"], check=True, capture_output=True)

bus = Gio.bus_get_sync(Gio.BusType.SESSION)
prompts, refuse, unanswered = [], set(), []


def serve(name, path, xml, answer):
    node = Gio.DBusNodeInfo.new_for_xml(xml)
    bus.register_object(path, node.interfaces[0], lambda *a: answer(a[5], a[6]), None, None)
    Gio.bus_own_name_on_connection(bus, name, Gio.BusNameOwnerFlags.NONE, None, None)


def polkit(params, call):
    if call.get_method_name() == "CancelCheckAuthorization":
        for question, asked in [q for q in unanswered if q[0] == params.unpack()[0]]:
            unanswered.remove((question, asked))
            asked.return_dbus_error("org.freedesktop.PolicyKit1.Error.Cancelled", "taken back")
        call.return_value(None)
        return
    _subject, action, details, _flags, question = params.unpack()
    prompts.append((action, details.get("polkit.message", "")))
    if "wait" in refuse:
        unanswered.append((question, call))
        return
    dismissed = {"polkit.dismissed": "true"} if action in refuse else {}
    call.return_value(GLib.Variant("((bba{ss}))", ((action not in refuse, False, dismissed),)))


def login(_params, call):
    read, _write = os.pipe()
    call.return_value_with_unix_fd_list(GLib.Variant("(h)", (0,)), Gio.UnixFDList.new_from_array([read]))


serve("org.freedesktop.PolicyKit1", "/org/freedesktop/PolicyKit1/Authority",
      """<node><interface name="org.freedesktop.PolicyKit1.Authority"><method name="CheckAuthorization">
      <arg type="(sa{sv})" direction="in"/><arg type="s" direction="in"/><arg type="a{ss}" direction="in"/>
      <arg type="u" direction="in"/><arg type="s" direction="in"/><arg type="(bba{ss})" direction="out"/></method>
      <method name="CancelCheckAuthorization"><arg type="s" direction="in"/></method></interface></node>""", polkit)
serve("org.freedesktop.login1", "/org/freedesktop/login1",
      """<node><interface name="org.freedesktop.login1.Manager"><method name="Inhibit"><arg type="s" direction="in"/>
      <arg type="s" direction="in"/><arg type="s" direction="in"/><arg type="s" direction="in"/>
      <arg type="h" direction="out"/></method></interface></node>""", login)

# Runs the program as systemd would and then what comes after it.
stubs = tmp / "bin"
stubs.mkdir()
(stubs / "systemd-run").write_text("""#!/bin/sh
for word; do
    case $word in
        --property=ExecStopPost=:*) after=${word#--property=ExecStopPost=:};;
        --setenv=*) export "${word#--setenv=}";;
    esac
done
while [ "$1" != -- ]; do shift; done
shift
("$@"; eval "$after") > /dev/null 2>&1 &
""")
(stubs / "systemctl").write_text("#!/bin/sh\nexit 3\n")
android = tmp / "android"
android.mkdir()
runner = android / "droiduin"
for stub in stubs.iterdir():
    stub.chmod(0o755)

log, state, started = tmp / "log", tmp / "state", tmp / "started"
state.mkdir()
started.write_text("")
env = dict(os.environ, DBUS_SYSTEM_BUS_ADDRESS=os.environ["DBUS_SESSION_BUS_ADDRESS"], STATE_DIRECTORY=str(state),
           HOME=str(home), ANDROMEDA_STORE_FILES=str(state / "files"), ANDROMEDA_APP_FILE=str(BIN / "andromeda-app-file"),
           XDG_DATA_HOME=str(home / ".local/share"), XDG_CACHE_HOME=str(home / ".cache"), PATH=f"{stubs}:{os.environ['PATH']}",
           ANDROMEDA_STORE_REPO_FILE=str(tmp / "no-flathub"), RUST_LOG="debug", FL_LOG=str(started), FL_SLEEP="1", LANG="C.UTF-8",
           ANDROMEDA_ANDROID_RUNNER=str(runner), FL_ANDROID=str(android), no_proxy="127.0.0.1", NO_PROXY="127.0.0.1")
ctx = GLib.MainContext.default()
daemons = [subprocess.Popen([str(BIN / name)], env=env, stderr=log.open("a"))
           for name in ("andromeda-update-helper", "andromeda-store") if APT or name == "andromeda-store"]
sizes = []


def check(what, ok, more=""):
    if not ok:
        print(f"FAIL: {what} {more}\n{log.read_text()[-6000:]}")
        sys.exit(1)
    print(f"ok: {what}", flush=True)


def call(method, form="", *args, error=None):
    answer = []
    bus.call(STORE, PATH, STORE, method, GLib.Variant(form, args) if form else None, None,
             Gio.DBusCallFlags.NO_AUTO_START, 120_000, None, lambda _bus, result: answer.append(result))
    while not answer:
        ctx.iteration(True)
    try:
        value = bus.call_finish(answer[0]).unpack()
        if error is not None:
            check(f"{method} is refused: {error}", False, value)
        return value[0] if value else None
    except GLib.Error as e:
        check(f"{method} is refused: {error}", error is not None and error in e.message, e.message)


def jobs():
    get = GLib.Variant("(ss)", (STORE, "Jobs"))
    return bus.call_sync(STORE, PATH, "org.freedesktop.DBus.Properties", "Get", get, None, 0, 5000, None).unpack()[0]


def job(number):
    return next(row for row in jobs() if row[0] == number)


def until(what, ready, seconds=60):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        while ctx.iteration(False):
            pass
        if value := ready():
            return value
        time.sleep(0.02)
    check(what, False, "too long")


def ended(number, how):
    row = until(f"the end of job {number}", lambda: (j := job(number))[3] not in ("waiting", "running") and j)
    check(f"{row[1]} {row[2]}: {how}", row[3] == how, row)
    return row


def install(file, accepted=None, how="done", look=None):
    look = look or call("LookInside", "(s)", str(file))
    accepted = look.get("accept", []) if accepted is None else accepted
    return ended(call("InstallFile", "(ssas)", str(file), look["stamp"], accepted), how)


def yours():
    return {row["id"]: row for row in call("Yours")}


def as_before(what, before):
    now = (packages(), manual())
    changed = sorted(set("".join(now).splitlines()) ^ set("".join(before).splitlines()))
    check(what, now == before and not Path(SOURCE).exists() and not Path("/etc/fl-notes.conf").exists(), changed)


def test_debs():
    clean = (packages(), manual())
    file = notes("1.0", "setup.bin")
    quick, look = call("LookAt", "(s)", str(file)), call("LookInside", "(s)", str(file))
    check("a package is known by what is in it, not by its name", (quick["kind"], quick["name"], quick["maker"], quick["version"])
          == ("deb", "Fl Notes", "Ada Maker", "1.0"), quick)
    check("it tells its real name and brings its picture", (look["name"], look["summary"]) == ("Fine Notes", "Write things down")
          and Path(look["icon"]).read_bytes() == PNG, look)
    check("it says what comes along", look["adds"] == ["fl-lib"] and look["removes"] == [] and look["accept"] == []
          and FILLER < look["download"] < FILLER + 100_000 and look["fits"] == "" and "here" not in look, look)
    as_before("looking changes nothing", clean)

    refuse.add("org.andromeda.store.install-file")
    install(file, how="cancelled")
    refuse.clear()
    as_before("a closed password question changes nothing", clean)
    check("the question names the package", prompts[-1][1] == "Authentication is required to install fl-notes 1.0 from a file", prompts)
    refuse.add("wait")
    number = call("InstallFile", "(ssas)", str(file), look["stamp"], [])
    until("the password question", lambda: unanswered)
    call("Cancel", "(u)", number)
    ended(number, "cancelled")
    check("an install that is taken back takes its password question along", not unanswered)
    refuse.clear()
    row = install(file)
    check("its download and the file itself make the size", row[5] == look["download"] + look["size"], row)
    check("it is here with what it needs", here("fl-notes") == "1.0" and here("fl-lib") == "1.0" and Path(SOURCE).exists())
    mine = yours()["deb/fl-notes"]
    check("it stands among your apps", (mine["name"], mine["source"], mine["launch"], mine["developer"], mine["mine"])
          == ("Fine Notes", "file", "fl-notes", "Ada Maker", False) and Path(mine["icon"]).exists(), mine)
    look = call("LookInside", "(s)", str(file))
    check("a file of what is here says so", (look["here"], look["relation"], look["here-launch"]) == ("1.0", "same", "fl-notes"))

    look = call("LookInside", "(s)", str(notes("2.0", "Notes 2.deb")))
    check("a newer file says so", (look["here"], look["relation"], look["adds"]) == ("1.0", "newer", []), look)
    install(files / "Notes 2.deb")
    old = call("LookInside", "(s)", str(file))
    check("an older version is a question", old["relation"] == "older" and old["accept"] == ["downgrade"], old)
    check("and does not go in without its answer", install(file, [], "failed")[6] == "conflict" and here("fl-notes") == "2.0")
    install(notes("3.0", "bad.deb", postinst="exit 7"), how="failed")
    check("an update that fails leaves the version before", here("fl-notes") == "2.0" and Path(SOURCE).exists()
          and subprocess.run(["fl-notes"], capture_output=True, text=True, check=True).stdout == "2.0\n", here("fl-notes"))
    ended(call("Remove", "(sb)", "deb/fl-notes", False), "done")
    as_before("a removal takes the app, its settings, its source and what came with it", clean)
    check("and it is not among your apps", "deb/fl-notes" not in yours())
    call("Remove", "(sb)", "deb/fl-notes", False, error="is not installed")
    call("Remove", "(sb)", "deb/fl-base", False, error="is not installed")

    row = install(files / "bad.deb", how="failed")
    check("a failing script is named", row[6] == "script", row)
    as_before("and everything is as before", clean)

    Quiet.slow = True
    look = call("LookInside", "(s)", str(file))
    number = call("InstallFile", "(ssas)", str(file), look["stamp"], [])
    until("the download moves", lambda: job(number)[4] > 0)
    begun = time.monotonic()
    call("Cancel", "(u)", number)
    ended(number, "cancelled")
    Quiet.slow = False
    check("a cancel is quick", time.monotonic() - begun < 5)
    as_before("and leaves nothing behind", clean)

    look = call("LookInside", "(s)", str(notes("1.0", "missing.deb", "Depends: fl-nowhere (>= 2), fl-lib\n")))
    check("what nobody has is named", look["missing"] == ["fl-nowhere"], look)
    install(files / "missing.deb", how="failed")
    as_before("and such a file changes nothing", clean)

    rival = notes("1.0", "rival.deb", "Conflicts: fl-base\n")
    look = call("LookInside", "(s)", str(rival))
    check("what would go is a question", look["accept"] == ["remove fl-base"] and look["removes"] == ["fl-base"], look)
    check("and stays without its answer", install(rival, [], "failed")[6] == "conflict" and here("fl-base") == "1.0")
    install(notes("1.0", "bad-rival.deb", "Conflicts: fl-base\n", postinst="exit 1"), how="failed")
    as_before("what went for an install that fails comes back", clean)
    install(rival)
    check("with it, it goes", here("fl-notes") == "1.0" and here("fl-base") != "1.0")
    ended(call("Remove", "(sb)", "deb/fl-notes", False), "done")

    install(notes("1.0", "stays.deb", "Depends: fl-stays, fl-lib\n"))
    ended(call("Remove", "(sb)", "deb/fl-notes", False), "done")
    check("a part that refuses to go does not hold the app back", not here("fl-notes") and here("fl-stays") == "1.0"
          and "deb/fl-notes" not in yours() and not subprocess.run(["dpkg", "--audit"], capture_output=True, check=True).stdout)

    look = call("LookInside", "(s)", str(file))
    file.write_bytes(file.read_bytes() + b"\n")
    call("InstallFile", "(ssas)", str(file), look["stamp"], [], error="changed: ")
    look = call("LookInside", "(s)", str(deb(files / "arm.deb", "fl-arm", "1.0", arch="riscv64")))
    check("a package for another processor says so", look["fits"] == "architecture" and "adds" not in look, look)
    call("InstallFile", "(ssas)", str(files / "arm.deb"), look["stamp"], [], error="architecture: ")


def test_appimages():
    data, menu = home / ".local/share/andromeda/apps", home / ".local/share/applications"

    def left():
        return [str(p.relative_to(home)) for p in home.rglob("*") if p.is_file() and "applications/mimeinfo" not in str(p)
                and ".cache/andromeda/app-files" not in str(p) and "flatpak" not in str(p) and "state" not in str(p)]

    before = left()
    file = appimage("FinePaint-1.0-x86_64.AppImage", "1.0")
    os.setxattr(file, "user.xdg.origin.url", b"https://github.com/test/paint/releases/x")
    look = call("LookInside", "(s)", str(file))
    check("an AppImage tells what it is", (look["kind"], look["name"], look["version"], look["host"], look["fits"])
          == ("appimage", "Fine Paint", "1.0", "github.com", "") and Path(look["icon"]).read_bytes() == PNG, look)

    call("OpenOnce", "(sss)", str(file), look["stamp"], "token")
    until("it is open", lambda: started.read_text())
    copy = started.read_text().split()[1]
    check("it opens from a copy, with its own words", started.read_text().split()[2:] == ["--calm"] and Path(copy).is_dir())
    until("its copy goes when it is closed", lambda: not Path(copy).exists())
    check("opening once leaves nothing", left() == before and "appimage/org.test.finepaint" not in yours(), left())

    asked = len(prompts)
    install(file)
    entry = menu / "org.test.FinePaint.desktop"
    mine = yours()["appimage/org.test.finepaint"]
    check("it is installed without a password", len(prompts) == asked and mine["mine"] and mine["source"] == "file"
          and (mine["name"], mine["launch"], mine["version"]) == ("Fine Paint", "org.test.FinePaint", "1.0"), mine)
    words = dict(line.split("=", 1) for line in entry.read_text().splitlines() if "=" in line)
    program = words["Exec"].split('"')[1]
    check("the launcher finds it", Path(program).is_relative_to(data) and words["Exec"].endswith('" --calm %U')
          and Path(words["Icon"]).read_bytes() == PNG, words)
    started.write_text("")
    subprocess.run([program, "x"], env=env | {"FL_SLEEP": "0"}, check=True)
    check("and it starts from its folder", started.read_text().split()[0] == "1.0"
          and Path(started.read_text().split()[1]).is_relative_to(data), started.read_text())

    file.unlink()
    check("it stays when the downloaded file goes", Path(program).exists())
    newer = appimage("paint (1)", "1.10")
    look = call("LookInside", "(s)", str(newer))
    check("a newer file under any name is its next version", (look["kind"], look["here"], look["relation"])
          == ("appimage", "1.0", "newer"), look)
    install(newer)
    check("and takes its place", yours()["appimage/org.test.finepaint"]["version"] == "1.10" and len(list(data.iterdir())) == 1)
    waiting = call("RemoveSoon", "(asbu)", ["appimage/org.test.finepaint"], False, 30)[0]
    call("Cancel", "(u)", waiting)
    check("a removal can be taken back", job(waiting)[3] == "cancelled" and entry.exists())
    ended(call("Remove", "(sb)", "appimage/org.test.finepaint", False), "done")
    check("a removal leaves nothing", left() == before and not list(data.iterdir()), left())

    for name in ("etc", "../../x"):
        call("Remove", "(sb)", f"appimage/{name}", False, error="is not installed")
    part = files / "part.AppImage"
    part.write_bytes(newer.read_bytes()[: newer.stat().st_size // 2])
    look = call("LookInside", "(s)", str(part))
    check("a download that stopped says how much is here", look["cut"] and look["size"] * 2 // look["whole"] == 1
          or look["cut"] and abs(look["whole"] - newer.stat().st_size) < 8192, look)
    call("InstallFile", "(ssas)", str(part), look["stamp"], [], error="broken")


def test_android():
    def asked():
        return (android / "calls").read_text().splitlines()

    id_, launch = "apk/org.test.fine_notes", "droiduin-org.test.fine_notes"
    file = apk("Fine-Notes-1.0-android.apk", picture=PNG.hex())
    look = call("LookInside", "(s)", str(file))
    check("without droiduin an Android app says what is missing", (look["kind"], look["fits"], look["name"])
          == ("apk", "runner", "Fine Notes") and "here" not in look, look)
    call("InstallFile", "(ssas)", str(file), look["stamp"], [], error="runner: ")
    check("and none is among your apps", id_ not in yours())

    runner.write_text(RUNNER)
    runner.chmod(0o755)
    quick, look = call("LookAt", "(s)", str(file)), call("LookInside", "(s)", str(file))
    check("an Android app is known at once", (quick["kind"], quick["fits"]) == ("apk", ""), quick)
    check("it tells its name, version and icon", (look["name"], look["version"], look["package"], look["fits"], look["accept"])
          == ("Fine Notes", "1.0", "org.test.fine_notes", "", []) and Path(look["icon"]).read_bytes() == PNG, look)
    check("looking installs nothing", {line.split()[0] for line in asked()} <= {"inspect", "list", "settings"}, asked())

    prompted = len(prompts)
    install(file, look=look)
    mine = yours()[id_]
    check("it is installed without a password and stands among your apps", len(prompts) == prompted and mine["mine"]
          and (mine["name"], mine["version"], mine["source"], mine["launch"], mine["bytes"], mine["permissions"])
          == ("Fine Notes", "1.0", "file", launch, 5000, []) and Path(mine["icon"]).exists(), mine)
    check("its own files are counted", call("OwnFiles", "(as)", [id_, "org.x.Y"]) == [700, 0])

    look = call("LookInside", "(s)", str(file))
    check("the same version says so", (look["here"], look["relation"], look["here-id"], look["here-launch"])
          == ("1.0", "same", id_, launch), look)
    newer = apk("notes (1)", "1.1", 11, bundle=True)
    look = call("LookInside", "(s)", str(newer))
    check("one in parts is known under any name", (look["kind"], look["fits"], look["relation"]) == ("apk", "", "newer"), look)
    (android / "wait").touch()
    number = call("InstallFile", "(ssas)", str(newer), look["stamp"], [])
    until("droiduin works", lambda: asked()[-1] == "install app.apks")
    call("Cancel", "(u)", number, error="cannot be stopped")
    (android / "wait").unlink()
    ended(number, "done")
    check("and is an update", yours()[id_]["version"] == "1.1")
    look = call("LookInside", "(s)", str(file))
    check("an older one says so", (look["here"], look["relation"]) == ("1.1", "older"), look)

    other = apk("other.apk", "2.0", 20, maker="eve", signature="broken base.apk: no digest")
    look = call("LookInside", "(s)", str(other))
    check("a changed file and another maker are questions", look["accept"] == ["unsigned", "other-maker"]
          and look["signature"] == "broken" and look["other-maker"], look)
    check("and it does not go in without their answers", install(other, ["unsigned"], "failed")[6] == "conflict"
          and yours()[id_]["version"] == "1.1")
    install(other)
    check("with them droiduin is told", "install --as-unsigned --replace-signers app.apk" in asked(), asked()[-4:])
    look = call("LookInside", "(s)", str(apk("nobody.apk", "3.0", 30, maker="eve", signature="unsigned")))
    check("one that nobody signed is a warning only", (look["signature"], look["accept"]) == ("none", []), look)

    look = call("LookInside", "(s)", str(apk("phone.apk", package="org.test.phone", native_code="needs-arm-translation",
                                             refused="only for arm64-v8a")))
    check("an app only for phones says so", (look["fits"], look["why"]) == ("phone", "only for arm64-v8a"), look)
    call("InstallFile", "(ssas)", str(files / "phone.apk"), look["stamp"], [], error="phone: ")
    look = call("LookInside", "(s)", str(apk("odd.apk", unreadable="no base APK")))
    check("what droiduin can't read has its reason", (look["fits"], look["why"], look["name"]) == ("refused", "no base APK", "odd"), look)
    row = install(apk("fails.apk", package="org.test.fails", fails="no space left"), how="failed")
    check("a failure has droiduin's reason", (row[6], row[7]) == ("android", "no space left"), row)

    part = files / "part.apk"
    part.write_bytes(file.read_bytes()[:600])
    look = call("LookInside", "(s)", str(part))
    check("half a download is no app", look["kind"] == "apk" and look["cut"], look)
    with zipfile.ZipFile(files / "photos.apk", "w") as archive:
        archive.writestr("a.jpg", b"")
    check("an archive under an app's name is no app", call("LookInside", "(s)", str(files / "photos.apk"))["kind"] == "other")

    waiting = call("RemoveSoon", "(asbu)", [id_], False, 30)[0]
    call("Cancel", "(u)", waiting)
    check("a removal can be taken back", job(waiting)[3] == "cancelled" and id_ in yours())
    ended(call("Remove", "(sb)", id_, False), "done")
    check("a removal keeps its files", "uninstall --keep-data org.test.fine_notes" in asked() and id_ not in yours())
    install(file)
    ended(call("Remove", "(sb)", id_, True), "done")
    check("unless they are to go too", "uninstall org.test.fine_notes" in asked())
    call("Remove", "(sb)", "apk/../../x", False, error="is not installed")


def test_real_droiduin():
    runner.unlink()
    runner.symlink_to(os.environ["DROIDUIN"])
    for file in sorted(Path(os.environ["APKS"]).rglob("*.apk")):
        look = call("LookInside", "(s)", str(file))
        check(f"droiduin knows {file.name}: {look['name']} {look['version']}, {look['package']}", look["fits"] == ""
              and (not look["icon"] or Path(look["icon"]).read_bytes().startswith(b"\x89PNG")), look)
    half = files / "half.apk"
    half.write_bytes(file.read_bytes()[: file.stat().st_size // 2])
    check("half of it is no app", call("LookInside", "(s)", str(half))["cut"])


try:
    until("the store", lambda: Gio.DBusConnection.call_sync(
        bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "NameHasOwner",
        GLib.Variant("(s)", (STORE,)), None, 0, 5000, None).unpack()[0])
    (files / "page.deb").write_text("<!DOCTYPE html><html><title>Sign in</title></html>")
    (files / "empty.deb").write_bytes(b"")
    (files / "photo.deb").write_bytes(PNG)
    kinds = [call("LookInside", "(s)", str(files / f"{name}.deb"))["kind"] for name in ("page", "empty", "photo")]
    check("a file that is no app says what it is", kinds == ["page", "empty", "other"], kinds)
    call("LookInside", "(s)", str(files / "nothing"), error="gone: ")
    call("LookInside", "(s)", "relative", error="gone: ")
    if APT:
        test_debs()
    elif not ANDROID:
        look = call("LookInside", "(s)", str(notes("1.0", "notes.deb")))
        check("a Debian package is for other systems", look["fits"] == "distribution" and look["name"] == "Fine Notes", look)
        call("InstallFile", "(ssas)", str(files / "notes.deb"), look["stamp"], [], error="distribution: ")
    if not ANDROID:
        test_appimages()
    test_android()
    if "DROIDUIN" in os.environ:
        test_real_droiduin()
    print("PASS")
finally:
    for daemon in daemons:
        daemon.terminate()
        daemon.wait()
    if APT:
        Path("/var/lib/dpkg/info/fl-stays.prerm").unlink(missing_ok=True)
        subprocess.run(["apt-get", "purge", "-y", "-qq", "fl-*"], capture_output=True, check=False)
        LIST.unlink(missing_ok=True)
        Path(SOURCE).unlink(missing_ok=True)
        for file in aside:
            shutil.move(tmp / f"aside-{file.name}", file)
    server.shutdown()
    shutil.rmtree(tmp)
