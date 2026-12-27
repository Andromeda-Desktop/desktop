#!/usr/bin/env python3
# A folder of the same file system mounted inside a root (a bind mount) is searched like any other: at a start, below
# another one, over a folder that has files, and when it comes or goes while `andromeda-index serve` runs. Another file
# system stays out. Runs in its own mount namespace; skipped where a user may not make one.
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time

SKIPPED = 77
if len(sys.argv) == 2:
    if subprocess.run(["unshare", "-Urm", "true"], stderr=subprocess.DEVNULL).returncode != 0:
        sys.exit(SKIPPED)
    os.execvp("unshare", ["unshare", "-Urm", sys.executable, *sys.argv, "inside"])

exe = sys.argv[1]
base = tempfile.mkdtemp(prefix="bind-mount-test-")
home = os.path.join(base, "home")
env = dict(os.environ, HOME=home, XDG_STATE_HOME=os.path.join(base, "state"),
           XDG_RUNTIME_DIR=os.path.join(base, "run"))
sock_path = os.path.join(env["XDG_RUNTIME_DIR"], "andromeda-index.sock")
os.makedirs(env["XDG_RUNTIME_DIR"])
failures = []


def check(ok, what):
    if not ok:
        failures.append(what)
        print("FAIL:", what, file=sys.stderr)


def wait(done, seconds=5):
    deadline = time.monotonic() + seconds
    while not done():
        if time.monotonic() > deadline:
            return False
        time.sleep(0.02)
    return True


def write(path, text):
    path = os.path.join(base, path)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "r+" if os.path.exists(path) else "w") as f:
        f.write(text)


def mount(source, folder):
    os.makedirs(os.path.join(home, folder), exist_ok=True)
    how = ["-t", "tmpfs", "none"] if source is None else ["--bind", os.path.join(base, source)]
    subprocess.run(["mount", *how, os.path.join(home, folder)], check=True)


def start():
    if os.path.exists(sock_path):
        os.remove(sock_path)
    process = subprocess.Popen([exe, "serve", home], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    check(wait(lambda: os.path.exists(sock_path)), "the service listens")
    client = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    client.settimeout(10)
    client.connect(sock_path)
    return process, client


def found(word, match="n"):
    conn.sendall(f"query 50 {word}\n".encode())
    data = b""
    while not data.endswith(b"\n\n") and data != b"\n":
        data += conn.recv(65536)
    rows = [row.split("\t") for row in data.decode().split("\n") if row]
    return sorted(os.path.relpath(row[0], home) for row in rows if row[4] == match)


write("music/album/tune-a.txt", "zebrafish\n")
write("covers/tune-b.txt", "zebrafish\n")
write("late/deep/tune-late.txt", "zebrafish\n")
write("home/Pictures/tune-under.txt", "zebrafish\n")
write("home/Empty/.keep", "")
mount("music", "My Music")
os.makedirs(os.path.join(base, "music", "covers"))
mount("covers", "My Music/covers")
mount(None, "Stick")
write("home/Stick/tune-stick.txt", "zebrafish\n")
at_start = ["My Music/album/tune-a.txt", "My Music/covers/tune-b.txt", "Pictures/tune-under.txt"]

daemon, conn = start()
try:
    check(wait(lambda: found("tune") == at_start), "files in bind mounts are found, those of another file system are not")
    check(wait(lambda: found("zebrafish", "c") == at_start), "and so is their text")
    write("home/My Music/covers/tune-b.txt", "wolverine digs\n")
    check(wait(lambda: found("wolverine", "c") == ["My Music/covers/tune-b.txt"]), "an edit in one is found")

    mount("late", "Empty")
    check(wait(lambda: "Empty/deep/tune-late.txt" in found("tune")), "one mounted while the service runs is found")
    mount("late", "Pictures")
    check("Pictures/tune-under.txt" not in found("tune"), "files under a new mount leave the answers at once")
    check(wait(lambda: "Pictures/deep/tune-late.txt" in found("tune")), "and those in it are found")
    subprocess.run(["umount", os.path.join(home, "Pictures")], check=True)
    check(wait(lambda: "Pictures/tune-under.txt" in found("tune")), "the files under it are back when it is unmounted")
    check(not any("Pictures/deep" in path for path in found("tune")), "and its own are gone")
    check(wait(lambda: "Pictures/tune-under.txt" in found("zebrafish", "c")), "their text is found again")
    write("home/Pictures/tune-under.txt", "armadillo digs\n")
    check(wait(lambda: found("armadillo", "c") == ["Pictures/tune-under.txt"]), "an edit there is found")

    conn.close()
    daemon.terminate()
    daemon.wait()
    write("home/My Music/album/tune-a.txt", "capybaras\n")
    daemon, conn = start()
    check(wait(lambda: found("capybaras", "c") == ["My Music/album/tune-a.txt"]), "an edit while the service was down is found")
    conn.close()
finally:
    daemon.kill()
    daemon.wait()
    for folder in ("Empty", "Stick", "My Music/covers", "My Music"):
        subprocess.run(["umount", os.path.join(home, folder)], stderr=subprocess.DEVNULL)
    shutil.rmtree(base)

print("PASS" if not failures else f"{len(failures)} failures")
sys.exit(1 if failures else 0)
