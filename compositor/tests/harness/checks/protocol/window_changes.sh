#!/usr/bin/env bash
# window.changes: the first look asks for the whole window, a quiet window reports nothing, a small change reports a
# small area once, a client that redraws everything reports everything, and a new size asks for the whole window again.
set -euo pipefail

python3 - "$ANDROMEDA_RUNTIME_DIR/andromeda-provider-wayland-0.sock" "$ANDROMEDA_RUNTIME_DIR" << 'PY'
import json
import os
import socket
import subprocess
import sys
import time

path, runtime = sys.argv[1:]
sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
sock.settimeout(10)
sock.connect(path)
lines = sock.makefile("r", encoding="utf-8")
windows = []


def read():
    global windows
    message = json.loads(lines.readline())
    windows = message.get("delta", {}).get("windows", windows)
    return message


def call(action, **args):
    sock.sendall((json.dumps({"op": "call", "id": "c", "action": action, "args": args}) + "\n").encode())
    while (message := read())["op"] != "result":
        pass
    return message


def changes(window, **args):
    result = call("window.changes", id=window, **args)
    check(result["ok"], result)
    return result["value"]


def check(condition, what):
    if not condition:
        print(f"FAIL: {what}")
        sys.exit(1)


def until(probe, what):
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        if (value := probe()) is not None:
            return value
        time.sleep(0.02)
    check(False, what)


def quiet(window):
    return until(lambda: (now := changes(window))["quiet_ms"] >= 300 and now or None, "the window never went quiet")


def pixels(report):
    return sum(area["width"] * area["height"] for area in report["areas"])


read(), read()
fifo = f"{runtime}/term"
os.mkfifo(fifo)
foot = subprocess.Popen(["foot", "--title=changes", "sh", "-c", f"printf '\\033[?25l'; cat {fifo}; sleep 120"],
                        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
busy = None
try:
    while not windows:
        read()
    term = windows[0]["id"]
    first = quiet(term)
    whole = {"x": 0, "y": 0, "width": first["width"], "height": first["height"]}
    check(first["whole"] and first["areas"] == [whole], f"first look: {first}")

    still = changes(term, since=first["rev"])
    check(not still["whole"] and still["areas"] == [] and still["rev"] == first["rev"], f"a quiet window: {still}")

    with open(fifo, "w") as pipe:
        pipe.write("x")
        pipe.flush()
        typed = until(lambda: (now := changes(term, since=first["rev"]))["areas"] and now or None, "no change seen")
        check(not typed["whole"] and pixels(typed) * 20 < first["width"] * first["height"], f"one letter: {typed}")
        settled = quiet(term)
        check(changes(term, since=settled["rev"])["areas"] == [], "a change is reported twice")
        check(changes(term, since=first["rev"])["areas"], "a second reader misses the change")

        subprocess.run([os.environ["ANDROMEDA"], "msg", "window-toggle-fullscreen"], check=True, stdout=subprocess.DEVNULL)
        resized = until(lambda: (now := changes(term, since=settled["rev"]))["whole"] and now or None,
                        "a new size does not ask for the whole window")
        check((resized["width"], resized["height"]) != (first["width"], first["height"]), f"the same size: {resized}")

        busy = subprocess.Popen(["./build-debug/tests/background-client", "busy"], stdout=subprocess.DEVNULL)
        while len(windows) < 2:
            read()
        other = next(w["id"] for w in windows if w["id"] != term)
        seen = changes(other)
        full = until(lambda: (now := changes(other, since=seen["rev"]))["areas"] and now or None, "no redraw seen")
        check(pixels(full) == full["width"] * full["height"], f"a full redraw: {full}")

    bad = call("window.changes", id=term, since=-1)
    check(bad["error"]["code"] == "invalid_argument", bad)
finally:
    foot.kill()
    if busy is not None:
        busy.kill()
PY
