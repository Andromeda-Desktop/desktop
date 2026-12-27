#!/usr/bin/env python3
# `andromeda-index serve` gives back the memory of a search once nobody searches, also with a client connected, and the
# first search after that knows every change made meanwhile.
import os
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import time

FOLDERS, PER_FOLDER = 150, 200
NAMES_KB = FOLDERS * PER_FOLDER * 50 // 1024  # about 56 bytes a name

exe = sys.argv[1]
base = tempfile.mkdtemp(prefix="idle-memory-")
home = os.path.join(base, "home")
docs = os.path.join(home, "Documents")
env = dict(os.environ, HOME=home, XDG_STATE_HOME=os.path.join(base, "state"),
           XDG_RUNTIME_DIR=os.path.join(base, "run"))
os.makedirs(env["XDG_RUNTIME_DIR"])
os.makedirs(os.path.join(docs, "trip"))
for d in range(FOLDERS):
    os.makedirs(os.path.join(home, f"set-{d}"))
    for i in range(PER_FOLDER):
        open(os.path.join(home, f"set-{d}", f"picture-{d}-{i}.raw"), "w").close()
for name in ("budget-old.ods", "budget-gone.ods", "trip/budget-inside.ods"):
    open(os.path.join(docs, name), "w").close()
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
        time.sleep(0.1)
    return True


def found(conn, words):
    conn.sendall(f"query 50 {words}\n".encode())
    data = b""
    while not data.endswith(b"\n\n") and data != b"\n":
        data += conn.recv(65536)
    return sorted(os.path.relpath(row.split("\t")[0], docs) for row in data.decode().split("\n") if row)


def own_kb(pid):
    with open(f"/proc/{pid}/smaps_rollup") as f:
        text = f.read()
    return sum(int(re.search(rf"^{key}:\s+(\d+)", text, re.M)[1]) for key in ("Pss_Anon", "SwapPss"))


daemon = subprocess.Popen([exe, "serve", home], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
try:
    sock_path = os.path.join(env["XDG_RUNTIME_DIR"], "andromeda-index.sock")
    check(wait(lambda: os.path.exists(sock_path), 10), "the service listens")
    conn = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    conn.settimeout(20)
    conn.connect(sock_path)
    check(found(conn, "budget") == ["budget-gone.ods", "budget-old.ods", "trip/budget-inside.ods"], "the crawled files are found")
    searched = own_kb(daemon.pid)
    check(wait(lambda: own_kb(daemon.pid) <= searched - NAMES_KB, 60), "the names leave memory when nobody searches")

    os.rename(os.path.join(docs, "budget-old.ods"), os.path.join(docs, "budget-new.ods"))
    os.remove(os.path.join(docs, "budget-gone.ods"))
    os.rename(os.path.join(docs, "trip"), os.path.join(docs, "journey"))
    open(os.path.join(docs, "budget-fresh.ods"), "w").close()
    # The rows change without a search: its answer would load the names before the changes are applied to them.
    index = os.path.join(env["XDG_STATE_HOME"], "andromeda", "index.db-wal")
    written = os.stat(index).st_mtime_ns
    check(wait(lambda: os.stat(index).st_mtime_ns != written, 5), "the changes are written to the index")
    check(own_kb(daemon.pid) <= searched - NAMES_KB, "changes do not load the names")
    conn.sendall(b"load\n")
    check(conn.recv(16) == b"\n" and own_kb(daemon.pid) > searched - NAMES_KB, "a client can have them loaded before it searches")
    right = ["budget-fresh.ods", "budget-new.ods", "journey/budget-inside.ods"]
    check(wait(lambda: found(conn, "budget") == right, 2), "a search after the rest knows what changed in it")
    conn.close()
finally:
    daemon.terminate()
    daemon.wait()
    shutil.rmtree(base)

print("PASS" if not failures else f"{len(failures)} failures")
sys.exit(1 if failures else 0)
