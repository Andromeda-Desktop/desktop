#!/usr/bin/env bash
# window.changes: the first look asks for the whole window, a quiet window reports nothing, a small change reports a
# small area once, a client that redraws everything reports everything, and a new size asks for the whole window again.
# A wait answers after the change went quiet, or when its time is over, and holds up no other call. A menu is reported
# while it is open, and window.capture draws the window and the menu. A locked
# screen refuses both.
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


hello = read()
check(next(a for a in hello["actions"] if a["name"] == "window.capture")["internal"], "window.capture is not internal")
read()
fifo = f"{runtime}/term"
os.mkfifo(fifo)
foot = subprocess.Popen(["foot", "--title=changes", "sh", "-c", f"printf '\\033[?25l'; cat {fifo}; sleep 120"],
                        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
busy = None
menu = None
lock = None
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

        base = quiet(term)["rev"]
        start = time.monotonic()
        idle = changes(term, since=base, wait_ms=400)
        check(idle["rev"] == base and time.monotonic() - start >= 0.4, f"a wait for nothing: {idle}")
        sock.sendall((json.dumps({"op": "call", "id": "w", "action": "window.changes",
                                  "args": {"id": term, "since": base, "wait_ms": 8000}}) + "\n").encode())
        check(call("window.list")["id"] == "c", "a wait holds up the next call")
        start = time.monotonic()
        pipe.write("y")
        pipe.flush()
        while (message := read())["op"] != "result":
            pass
        check(message["id"] == "w" and message["value"]["areas"] and message["value"]["quiet_ms"] >= 200, message)
        check(time.monotonic() - start < 4, "a wait went on after the change")
        check(not call("window.changes", id=term, wait_ms=8001)["ok"], "a wait over the limit")

        busy = subprocess.Popen(["./build-debug/tests/background-client", "busy"], stdout=subprocess.DEVNULL)
        while len(windows) < 2:
            read()
        other = next(w["id"] for w in windows if w["id"] != term)
        seen = changes(other)
        full = until(lambda: (now := changes(other, since=seen["rev"]))["areas"] and now or None, "no redraw seen")
        check(pixels(full) == full["width"] * full["height"], f"a full redraw: {full}")

    known = {w["id"] for w in windows}
    menu = subprocess.Popen([os.environ["ANDROMEDA_POPUP_CLIENT"], "--popup-on-stdin"], stdin=subprocess.PIPE,
                            stdout=subprocess.DEVNULL)
    while not (new := [w["id"] for w in windows if w["id"] not in known]):
        read()
    menu_window = new[0]
    closed = quiet(menu_window)
    check(closed["popups"] == [], closed)
    menu.stdin.write(b"\n")
    menu.stdin.flush()
    opened = changes(menu_window, since=closed["rev"], wait_ms=8000)
    check(len(opened["popups"]) == 1 and opened["popups"][0]["changed"], f"an open menu: {opened}")
    check(not changes(menu_window, since=opened["rev"])["popups"][0]["changed"], "a menu that did not change")
    popup = opened["popups"][0]

    captured = call("window.capture", id=menu_window, since=closed["rev"])
    check(captured["ok"], captured)
    picture = captured["value"]
    check(picture["changes"]["popups"] == opened["popups"] and picture["pid"] == menu.pid, picture)
    with open(picture["path"], "rb") as file:
        data = file.read()
    check(os.stat(picture["path"]).st_mode & 0o777 == 0o600, "others can read the picture")
    os.unlink(picture["path"])
    check(len(data) == picture["stride"] * picture["height"], "the picture's size")

    def pixel(x, y):
        at = (y - picture["y"]) * picture["stride"] + (x - picture["x"]) * 4
        return data[at:at + 3]

    inside = pixel(popup["x"] + 5, popup["y"] + 5)
    outside = pixel(popup["x"] - 5 if popup["x"] > 5 else popup["x"] + popup["width"] + 5, popup["y"] + 5)
    edge = pixel(popup["x"] + popup["width"] - 1, popup["y"] + popup["height"] - 1)
    check(inside == edge != outside, f"the menu is not where it says: {inside} {edge} {outside} {picture}")

    menu.stdin.write(b"\n")
    menu.stdin.flush()
    gone = changes(menu_window, since=opened["rev"], wait_ms=8000)
    check(gone["popups"] == [] and gone["rev"] > opened["rev"], f"a closed menu: {gone}")
    check(any(a["x"] <= popup["x"] + 5 < a["x"] + a["width"] and a["y"] <= popup["y"] + 5 < a["y"] + a["height"]
              for a in gone["areas"]), f"what a closed menu covered is not reported: {gone} {popup}")

    bad = call("window.changes", id=term, since=-1)
    check(bad["error"]["code"] == "invalid_argument", bad)

    lock = subprocess.Popen([os.environ["ANDROMEDA_LOCK_CLIENT"]], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    check(lock.stdout.readline().strip() == b"locked", "the screen did not lock")
    for action in ("window.changes", "window.capture"):
        refused = call(action, id=term)
        check(not refused["ok"] and refused["error"]["code"] == "permission_denied", f"{action} under lock: {refused}")
    lock.stdin.write(b"unlock\n")
    lock.stdin.flush()
    lock.wait(5)
    left = [name for name in os.listdir(runtime) if name.startswith("andromeda-capture-")]
    check(left == [], f"pictures left behind: {left}")
finally:
    for child in (foot, busy, menu, lock):
        if child is not None:
            child.kill()
PY
