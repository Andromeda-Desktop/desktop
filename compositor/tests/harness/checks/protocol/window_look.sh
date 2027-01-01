#!/usr/bin/env bash
# window.look through the agent broker and a real terminal: a quiet window sends no picture, a typed letter sends a small
# one, a full redraw of the same pixels sends none, a menu comes as its own part, and following ten steps of work costs
# at most a quarter of the pixels of ten whole pictures.
set -euo pipefail

readonly AGENTD=${ANDROMEDA_AGENTD:-$ANDROMEDA_REPO/../system/target/debug/andromeda-agent-broker}
if [[ ! -x $AGENTD ]]; then
  echo "SKIP: needs andromeda-agentd (cargo build -p andromeda-agentd, or ANDROMEDA_AGENTD)"
  exit 0
fi

python3 - "$AGENTD" "$ANDROMEDA_RUNTIME_DIR" << 'PY'
import base64
import json
import os
import socket
import struct
import subprocess
import sys
import time

agentd, runtime = sys.argv[1:]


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


class Line:
    def __init__(self):
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.sock.settimeout(15)
        self.sock.connect(f"{runtime}/andromeda-agentd.sock")
        self.lines = self.sock.makefile("r", encoding="utf-8")

    def send(self, **request):
        self.sock.sendall((json.dumps(request) + "\n").encode())

    def read(self):
        return json.loads(self.lines.readline())


def allowed():
    """An agent that the user let into every window."""
    agent, shell = Line(), Line()
    agent.send(op="agent", name="look")
    me = agent.read()["value"]["agent"]
    shell.send(op="watch_agents")
    agent.send(op="access", reason="test")
    while not any(a["state"] == "asking" for a in shell.read().get("agents", [])):
        pass
    shell.send(op="answer", agent=me, event="allow", scope="all")
    check((reply := agent.read())["ok"], reply)
    return agent


def ask(**request):
    agent.send(**request)
    return agent.read()


def look(window, **args):
    reply = ask(op="act", action="window.look", args={"id": window, **args})
    check(reply["ok"], {k: v for k, v in reply.items() if k != "value"})
    value = reply["value"]
    for part in value["parts"]:
        if "png" in part:
            data = base64.b64decode(part["png"])
            check(data[:8] == b"\x89PNG\r\n\x1a\n", "not a PNG")
            part["size"] = struct.unpack(">II", data[16:24])
            part["png"] = len(data)
    check(value["pixels"] == sum(p["size"][0] * p["size"][1] for p in value["parts"] if "png" in p), value)
    return value


def window_named(title):
    listed = ask(op="act", action="window.list", args={})
    if not listed.get("ok"):
        return None
    return next((w["id"] for w in listed["value"] if w["title"] == title), None)


env = {**os.environ, "XDG_RUNTIME_DIR": runtime, "WAYLAND_DISPLAY": "wayland-0",
       "ANDROMEDA_AGENT_SHELL": os.path.realpath(sys.executable)}
env.pop("DBUS_SESSION_BUS_ADDRESS", None)
fifo = f"{runtime}/look-term"
os.mkfifo(fifo)
children = [subprocess.Popen([agentd], env=env, stdin=subprocess.DEVNULL)]
try:
    children.append(subprocess.Popen(["foot", "--title=look", "sh", "-c", f"printf '\\033[?25l'; cat {fifo}; sleep 120"],
                                     stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
    until(lambda: os.path.exists(f"{runtime}/andromeda-agentd.sock") or None, "the broker never listened")
    agent = allowed()
    term = until(lambda: window_named("look"), "the broker never listed the terminal")
    names = {action["name"] for action in ask(op="help")["value"]["actions"]}
    check("window.look" in names and "window.capture" not in names, names)

    first = look(term, wait_ms=3000, max_pixels=4000000)
    check(first["whole"] and len(first["parts"]) == 1 and first["pixels"] == first["width"] * first["height"], first)
    whole = first["pixels"]
    again = look(term, since=first["rev"])
    check(again["parts"] == [] and again["pixels"] == 0, again)
    check(look(term, max_pixels=100000)["pixels"] <= 100000, "over the budget")

    with open(fifo, "w") as pipe:
        def write(text):
            pipe.write(text)
            pipe.flush()

        write("x")
        typed = look(term, since=first["rev"], wait_ms=8000)
        check(typed["parts"] and 0 < typed["pixels"] * 20 < whole, typed)

        # Written over with itself: the terminal draws the cell again.
        write("\rx")
        same = look(term, since=typed["rev"], wait_ms=1500)
        check(same["parts"] == [] and same["pixels"] == 0, f"the same pixels: {same}")

        rev, spent, slowest = same["rev"], 0, 0.0
        for step in range(10):
            write(f"\r\nstep {step}: a line of output that a command could print")
            seen = look(term, since=rev, wait_ms=8000)
            check(seen["parts"], f"step {step} was missed")
            rev, spent = seen["rev"], spent + seen["pixels"]
            start = time.monotonic()
            look(term, since=first["rev"])
            slowest = max(slowest, time.monotonic() - start)
        share = spent / (10 * whole)
        check(share <= 0.25, f"ten steps cost {share:.1%} of ten whole pictures")

    children.append(subprocess.Popen([os.environ["ANDROMEDA_POPUP_CLIENT"], "--popup-on-stdin"], stdin=subprocess.PIPE,
                                     stdout=subprocess.DEVNULL))
    menu = until(lambda: next((w["id"] for w in ask(op="act", action="window.list", args={})["value"]
                               if w["id"] != term), None), "the menu's window never came")
    closed = look(menu, wait_ms=3000)
    children[-1].stdin.write(b"\n")
    children[-1].stdin.flush()
    opened = look(menu, since=closed["rev"], wait_ms=8000)
    popups = [part for part in opened["parts"] if part.get("popup")]
    check(len(popups) == 1 and opened["pixels"] * 10 < closed["width"] * closed["height"], opened)
    left = [name for name in os.listdir(runtime) if name.startswith("andromeda-capture-")]
    check(left == [], f"pictures left behind: {left}")
    print(f"one letter {typed['pixels'] / whole:.2%} of a whole picture, ten steps {share:.2%} of ten, "
          f"a menu {opened['pixels'] / (closed['width'] * closed['height']):.2%}, a look at most {slowest * 1000:.0f} ms")
finally:
    for child in children:
        child.kill()
PY
