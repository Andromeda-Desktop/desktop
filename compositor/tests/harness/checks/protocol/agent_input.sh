#!/usr/bin/env bash
# An agent clicks, types, scrolls and drags in a GTK app on its hidden desktop while the user types in a terminal on
# their own: each gets exactly its own input. A click from before a menu opened, or from before a pause, is refused.
set -euo pipefail

readonly BROKER=${ANDROMEDA_AGENTD:-$ANDROMEDA_REPO/../system/target/debug/andromeda-agent-broker}
if [[ ! -x $BROKER ]]; then
  echo "SKIP: needs andromeda-agent-broker (cargo build -p andromeda-agentd, or ANDROMEDA_AGENTD)"
  exit 0
fi
if ! python3 -c 'import gi; gi.require_version("Gtk", "4.0")' 2> /dev/null; then
  echo "SKIP: needs GTK 4 for Python"
  exit 0
fi

cat > "$ANDROMEDA_RUNTIME_DIR/agent-app.py" << 'PY'
import sys

import gi

gi.require_version("Gdk", "4.0")
gi.require_version("Gtk", "4.0")
from gi.repository import Gdk, GLib, GObject, Gtk

log = open(sys.argv[1], "a", buffering=1)


def say(*words):
    print(*words, file=log)


Gtk.init()
for motion in ("gtk-cursor-blink", "gtk-enable-animations"):
    Gtk.Settings.get_default().set_property(motion, False)
window = Gtk.Window(title="form", decorated=False, default_width=600, default_height=400)
fixed = Gtk.Fixed()
window.set_child(fixed)
places = {}


def put(name, widget, x, y, width, height):
    widget.set_size_request(width, height)
    fixed.put(widget, x, y)
    places[name] = widget


entry = Gtk.Entry()
entry.connect("changed", lambda e: say("entry", e.get_text()))
put("entry", entry, 20, 20, 300, 40)
button = Gtk.Button(label="Save")
button.connect("clicked", lambda _: say("saved"))
put("button", button, 340, 20, 100, 40)
menu = Gtk.MenuButton(label="Menu")
item = Gtk.Button(label="Item")
item.connect("clicked", lambda _: say("item"))
menu.set_popover(Gtk.Popover(child=item))
put("menu", menu, 460, 20, 100, 40)
put("blank", Gtk.Label(), 20, 80, 100, 40)
scroller = Gtk.ScrolledWindow(child=Gtk.Label(label="\n".join(map(str, range(200)))))
scroller.get_vadjustment().connect("value-changed", lambda a: say("scrolled", int(a.get_value())))
put("scroller", scroller, 20, 140, 200, 200)
source = Gtk.Label(label="drag me")
drag = Gtk.DragSource()
drag.connect("prepare", lambda *_: Gdk.ContentProvider.new_for_value("cargo"))
source.add_controller(drag)
put("source", source, 260, 140, 120, 60)
target = Gtk.Label(label="here")
drop = Gtk.DropTarget.new(GObject.TYPE_STRING, Gdk.DragAction.COPY)
drop.connect("drop", lambda _t, value, *_: say("dropped", value) or True)
target.add_controller(drop)
put("target", target, 420, 260, 120, 60)
opener = Gtk.Button(label="Ask")
dialogs = []


def ask(_):
    dialogs.append(Gtk.Window(title="question", modal=True, transient_for=window, default_width=200, default_height=100))
    dialogs[-1].present()


opener.connect("clicked", ask)
put("opener", opener, 420, 140, 100, 40)
window.present()


def tell():
    for name, widget in places.items():
        ok, box = widget.compute_bounds(window)
        if not ok or box.get_width() < 2:
            return True
        say("at", name, int(box.get_x() + box.get_width() / 2), int(box.get_y() + box.get_height() / 2))
    say("ready")
    return False


GLib.timeout_add(100, tell)
GLib.MainLoop().run()
PY

python3 - "$BROKER" "$ANDROMEDA_RUNTIME_DIR" << 'PY'
import json
import os
import re
import socket
import subprocess
import sys
import time

broker, runtime = sys.argv[1:]
env = {**os.environ, "XDG_RUNTIME_DIR": runtime, "WAYLAND_DISPLAY": "wayland-0",
       "ANDROMEDA_AGENT_SHELL": os.path.realpath(sys.executable), "XDG_STATE_HOME": f"{runtime}/agent-state"}
env.pop("DBUS_SESSION_BUS_ADDRESS", None)


def check(condition, what):
    if not condition:
        print(f"FAIL: line {sys._getframe(1).f_lineno}: {what}")
        sys.exit(1)


def until(probe, what):
    deadline = time.monotonic() + 15
    while time.monotonic() < deadline:
        if (value := probe()) is not None:
            return value
        time.sleep(0.02)
    check(False, what)


def compositor(*args):
    done = subprocess.run([os.environ["ANDROMEDA"], *args], capture_output=True, text=True, timeout=20)
    check(done.returncode == 0, done)
    return done.stdout


def user_key(how, key):
    compositor("seat-key-test", how, str(key))


def read(path):
    try:
        with open(path, encoding="utf-8") as file:
            return file.read()
    except FileNotFoundError:
        return ""


class Shell:
    def __init__(self):
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.sock.settimeout(20)
        self.sock.connect(f"{runtime}/andromeda-agentd.sock")
        self.lines = self.sock.makefile("r", encoding="utf-8")
        self.send(op="watch_agents")

    def send(self, **line):
        self.sock.sendall((json.dumps(line) + "\n").encode())

    def state(self, wanted):
        while True:
            line = json.loads(self.lines.readline())
            for entry in line.get("agents", []):
                if entry["state"] == wanted:
                    return entry


children = []
try:
    children.append(subprocess.Popen([broker], env=env, stdin=subprocess.DEVNULL))
    until(lambda: os.path.exists(f"{runtime}/andromeda-agentd.sock") or None, "the broker never listened")
    typed = f"{runtime}/user-typed"
    children.append(subprocess.Popen(["foot", "--title=user", "sh", "-c", f"cat > {typed}"],
                                     stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
    agent = subprocess.Popen([broker, "mcp"], env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
    children.append(agent)

    def send(method, **params):
        agent.stdin.write(json.dumps({"jsonrpc": "2.0", "id": 1, "method": method, "params": params}) + "\n")
        agent.stdin.flush()

    def answer():
        reply = json.loads(agent.stdout.readline())
        check("result" in reply, reply)
        return reply["result"]

    def tool(name, **args):
        send("tools/call", name=name, arguments=args)
        return answer()

    def words(result):
        return "\n".join(c["text"] for c in result["content"] if c["type"] == "text")

    def rev_of(result):
        return int(re.search(r"rev (\d+)", words(result))[1])

    send("initialize", protocolVersion="2025-11-25", capabilities={}, clientInfo={"name": "t", "version": "1"})
    answer()
    shell = Shell()

    def allow(scope):
        send("tools/call", name="use_desktop", arguments={"reason": "test"})
        shell.send(op="answer", agent=shell.state("asking")["id"], event="allow", scope=scope)
        result = answer()
        check(not result.get("isError"), result)
        return shell.state("running")["id"]

    def window(title):
        found = re.search(rf'^(\S+) .* "{title}" on ', words(tool("windows")), re.M)
        return found and found[1]

    me = allow("all")
    mine = until(lambda: window("user"), "the user's terminal never came")
    refused = tool("input", id=mine, rev=rev_of(tool("look", id=mine)), steps=[{"type": "no"}])
    check(refused["isError"] and "separate desktop" in words(refused), refused)
    shell.send(op="answer", agent=me, event="stop")
    shell.state("none")

    me = allow("separate")
    log = f"{runtime}/agent-log"
    opened = tool("act", steps=[{"action": "app.open", "args": {
        "command": f"env GSK_RENDERER=cairo python3 {runtime}/agent-app.py {log}"}}])
    check(not opened.get("isError"), opened)
    until(lambda: "ready\n" in read(log) or None, "the app never came")
    at = {m[1]: [int(m[2]), int(m[3])] for m in re.finditer(r"^at (\S+) (\d+) (\d+)$", read(log), re.M)}
    form = until(lambda: window("form"), "the agent never saw its app")

    def heard(line):
        until(lambda: line in read(log).splitlines() or None, f"the app never heard {line!r}: {read(log)}")

    def look():
        return rev_of(tool("look", id=form, picture="never"))

    def enter(rev, *steps, **more):
        return tool("input", id=form, rev=rev, steps=list(steps), **more)

    # The window maps at its own size and is tiled right after.
    until(lambda: "window 600x400" not in words(tool("look", id=form, picture="never")) or None, "it was never tiled")
    rev = look()
    # The user types while the agent does.
    send("tools/call", name="input", arguments={"id": form, "rev": rev, "picture": "never", "steps": [
        {"click": at["entry"]}, {"type": "Grüße, 世界!"}, {"press": "ctrl+a"}, {"type": "Again"}]})
    for key in (35, 18, 38, 38, 24, 28):
        user_key("tap", key)
    done = answer()
    check(not done.get("isError"), done)
    heard("entry Grüße, 世界!")
    heard("entry Again")
    until(lambda: read(typed) == "hello\n" or None, f"the user's text is {read(typed)!r}")

    rev = rev_of(done)
    pressed = enter(rev, {"click": at["button"]})
    check(not pressed.get("isError"), pressed)
    heard("saved")
    check(read(log).splitlines().count("saved") == 1, "one click saved twice")

    rev = rev_of(enter(rev, {"move": at["blank"]}))
    nothing = enter(rev, {"click": at["blank"]}, {"type": "never"})
    check(nothing["isError"] and "changed nothing" in words(nothing), nothing)
    check("never" not in read(log), "a step ran after one that did nothing")

    rev = look()
    menu = enter(rev, {"click": at["menu"]})
    check("menu or popup" in words(menu), menu)
    stale = enter(rev, {"click": at["button"]})
    check(stale["isError"] and "stale" in words(stale), stale)
    check(read(log).splitlines().count("saved") == 1, "a stale click reached the app")
    x, y, width, height = map(int, re.search(r"menu or popup (-?\d+),(-?\d+) (\d+)x(\d+)", words(menu)).groups())
    picked = enter(rev_of(menu), {"click": [x + width // 2, y + height // 2]})
    check(not picked.get("isError"), picked)
    heard("item")

    until(lambda: None if "menu or popup" in words(tool("input", id=form, rev=look(), steps=[{"press": "Escape"}]))
          else True, "the menu stayed")
    rolled = enter(look(), {"scroll": [*at["scroller"], 0, 3]})
    check(not rolled.get("isError"), rolled)
    until(lambda: re.search(r"^scrolled [1-9]", read(log), re.M), "nothing scrolled")

    enter(look(), {"drag": [*at["source"], *at["target"]]})
    heard("dropped cargo")

    rev = look()
    for how, key in (("press", 125), ("press", 29), ("tap", 1), ("release", 29), ("release", 125)):
        user_key(how, key)
    shell.state("paused")
    held = enter(rev, {"click": at["button"]})
    check(held["isError"] and "paused" in words(held), held)
    shell.send(op="answer", agent=me, event="resume")
    shell.state("running")
    old = enter(rev, {"click": at["button"]})
    check(old["isError"] and "stale" in words(old), old)
    check(read(log).splitlines().count("saved") == 1, "a click from before the pause reached the app")
    check(not enter(look(), {"click": at["button"]}).get("isError"), "no input after a new look")
    until(lambda: read(log).splitlines().count("saved") == 2 or None, "the click after the pause was lost")

    asked = enter(look(), {"click": at["opener"]}, {"click": at["button"]})
    check(asked["isError"] and "stale" in words(asked) and '"question"' in words(asked), asked)
    check(read(log).splitlines().count("saved") == 2, "a click went past a dialog")

    check(read(typed) == "hello\n", f"the agent's keys reached the user: {read(typed)!r}")
    print("PASS")
finally:
    for child in children:
        child.kill()
PY
