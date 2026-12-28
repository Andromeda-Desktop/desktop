#!/usr/bin/env python3
# `andromeda-index serve` never shows an old state of a file: text written into an existing file is found, also in a
# folder that did not change for long and after an edit while the service was down, and an answer right after a change
# says what is on the disk.
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time

exe = sys.argv[1]
base = tempfile.mkdtemp(prefix="stale-test-")
home = os.path.join(base, "home")
old = os.path.join(home, "archive", "2019")
env = dict(os.environ, HOME=home, XDG_STATE_HOME=os.path.join(base, "state"),
           XDG_RUNTIME_DIR=os.path.join(base, "run"))
sock_path = os.path.join(env["XDG_RUNTIME_DIR"], "andromeda-index.sock")
seen_path = os.path.join(env["XDG_STATE_HOME"], "andromeda", "index.seen")
os.makedirs(env["XDG_RUNTIME_DIR"])
os.makedirs(old)
long_ago = time.time() - 200 * 86400
failures = []


def check(ok, what):
    if not ok:
        failures.append(what)
        print("FAIL:", what, file=sys.stderr)


def wait(done, seconds):
    deadline = time.monotonic() + seconds
    while not done():
        if time.monotonic() > deadline:
            return False
        time.sleep(0.02)
    return True


def write(name, text):
    with open(os.path.join(old, name), "r+" if os.path.exists(os.path.join(old, name)) else "w") as f:
        f.write(text)


def start():
    if os.path.exists(sock_path):
        os.remove(sock_path)
    process = subprocess.Popen([exe, "serve", home], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    check(wait(lambda: os.path.exists(sock_path), 10), "the service listens")
    client = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    client.settimeout(10)
    client.connect(sock_path)
    return process, client


# Written when the check of every file after a start ends.
def seen():
    return os.stat(seen_path).st_mtime_ns if os.path.exists(seen_path) else 0


def ask(line):
    conn.sendall(line.encode() + b"\n")
    data = b""
    while not data.endswith(b"\n\n") and data != b"\n":
        data += conn.recv(65536)
    return [row.split("\t") for row in data.decode().split("\n") if row]


def by_text(word):
    return sorted(os.path.basename(row[0]) for row in ask(f"query 20 {word}") if row[4] == "c")


def true_rows(rows):
    return all(os.path.exists(r[0]) and [int(r[1]), int(r[2])] == [os.stat(r[0]).st_mtime_ns, os.stat(r[0]).st_size]
               for r in rows if r[3] == "f")


for name in ("down.txt", "kept-time.txt", "live.txt"):
    write(name, "zebrafish swim\n")
for i in range(30):
    write(f"photo-{i:02}.raw", "x")
for name in os.listdir(old):
    os.utime(os.path.join(old, name), (long_ago, long_ago))
for folder in (old, os.path.dirname(old)):
    os.utime(folder, (long_ago, long_ago))

daemon, conn = start()
try:
    check(wait(lambda: by_text("zebrafish") == ["down.txt", "kept-time.txt", "live.txt"], 10), "the files are read")
    check(wait(seen, 10), "the first check ends")
    before = seen()
    conn.close()
    daemon.terminate()
    daemon.wait()

    write("down.txt", "wolverines dig a hole\n")
    write("kept-time.txt", "wolverine digs\n")
    os.utime(os.path.join(old, "kept-time.txt"), (long_ago, long_ago))
    daemon, conn = start()
    check(true_rows(ask("query 20 down.txt")), "the first answer has the size and time of a file edited while the service was down")
    check("down.txt" not in by_text("zebrafish"), "nor does its old text match")
    check(wait(lambda: by_text("wolverine") == ["down.txt", "kept-time.txt"], 10),
          "text written while the service was down is found, also with the old size and time")
    check(wait(lambda: seen() != before, 10), "the check after a start ends")
    write("live.txt", "armadillo digs a hole\n")
    check(wait(lambda: by_text("armadillo") == ["live.txt"], 5), "text written into a file of an old folder is found")

    for i in range(20):
        write("live.txt", f"armadillo{i} digs" + " deeper" * i + "\n")
        old_match = by_text(f"armadillo{i - 1}") if i > 0 else []
        rows = ask("query 20 live.txt")
        if old_match or not rows or not true_rows(rows):
            check(False, "an answer right after an edit has the present size and time and no match by the old text")
            break
    check(wait(lambda: by_text("armadillo19") == ["live.txt"], 5), "the last of many edits is found")

    for i in range(30):
        os.utime(os.path.join(old, f"photo-{i:02}.raw"), (long_ago + i, long_ago + i))
    for i in range(20, 30):
        os.remove(os.path.join(old, f"photo-{i:02}.raw"))
    rows = ask("query 10 photo")
    check(len(rows) == 10 and true_rows(rows), "deleted files leave an answer at once, and others fill it")
    rows = ask(f"newest 5 {old}")
    check(len(rows) == 5 and true_rows(rows) and rows[0][0].endswith("live.txt"), "so does the listing of a folder")
    conn.close()
finally:
    daemon.kill()
    daemon.wait()
    shutil.rmtree(base)

print("PASS" if not failures else f"{len(failures)} failures")
sys.exit(1 if failures else 0)
