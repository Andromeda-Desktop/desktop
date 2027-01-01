"""An agent in the windows a user shares, and that user: for the agent_live_* checks."""

import base64
import json
import os
import re
import socket
import subprocess
import sys
import threading
import time

broker, runtime, scenario = sys.argv[1:]
env = {**os.environ, "XDG_RUNTIME_DIR": runtime, "WAYLAND_DISPLAY": "wayland-0",
       "ANDROMEDA_AGENT_SHELL": os.path.realpath(sys.executable), "XDG_STATE_HOME": f"{runtime}/agent-state"}
env.pop("DBUS_SESSION_BUS_ADDRESS", None)
QUIET = {"stdout": subprocess.DEVNULL, "stderr": subprocess.DEVNULL}
KEYS = dict(zip("qwertyuiop", range(16, 26))) | dict(zip("asdfghjkl", range(30, 39))) | dict(zip("zxcvbnm", range(44, 51)))
KEYS[" "] = 57
SECRET = "the user's own"
typed = f"{runtime}/user-typed"
sentence = ""


def check(condition, what):
    if not condition:
        print(f"FAIL: line {sys._getframe(1).f_lineno}: {what}")
        sys.exit(1)


def until(probe, what, seconds=10):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        if value := probe():
            return value
        time.sleep(0.02)
    print(f"FAIL: line {sys._getframe(1).f_lineno}: {what() if callable(what) else what}")
    sys.exit(1)


def compositor(*args):
    done = subprocess.run([os.environ["ANDROMEDA"], *map(str, args)], capture_output=True, text=True, timeout=20)
    check(done.returncode == 0, done)
    return done.stdout


def read(path):
    try:
        with open(path, encoding="utf-8") as file:
            return file.read()
    except FileNotFoundError:
        return ""


def windows():
    return json.loads(compositor("windows", "--json"))


def focused():
    return next((w["title"] for w in windows() if w["focused"]), None)


def middle(title):
    box = next(w for w in windows() if w["title"] == title)
    return box["x"] + box["w"] // 2, box["y"] + box["h"] // 2


def user_types(text):
    global sentence
    for letter in text:
        compositor("seat-key-test", "tap", KEYS[letter])
    sentence += text


def clipboard():
    return subprocess.run(["wl-paste", "-n"], env=env, capture_output=True, text=True, timeout=10).stdout


children = []


def start(*command, **more):
    children.append(subprocess.Popen(command, env={**env, **more}, stdin=subprocess.PIPE, **QUIET))
    return children[-1]


def pointer(screen, *commands):
    return start(os.environ["ANDROMEDA_POINTER_CLIENT"], str(screen["width"]), str(screen["height"]),
                 *map(str, commands), "hold")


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
            for entry in json.loads(self.lines.readline()).get("agents", []):
                if entry["state"] == wanted:
                    return entry


class Agent:
    def __init__(self):
        self.process = subprocess.Popen([broker, "mcp"], env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
        children.append(self.process)
        self.send("initialize", protocolVersion="2025-11-25", capabilities={}, clientInfo={"name": "t", "version": "1"})
        self.answer()

    def send(self, method, **params):
        line = json.dumps({"jsonrpc": "2.0", "id": 1, "method": method, "params": params})
        self.process.stdin.write(line + "\n")
        self.process.stdin.flush()

    def answer(self):
        reply = json.loads(self.process.stdout.readline())
        check("result" in reply, reply)
        return reply["result"]

    def tool(self, name, **args):
        self.send("tools/call", name=name, arguments=args)
        return self.answer()

    def allow(self, scope, **more):
        self.send("tools/call", name="use_desktop", arguments={"reason": "test"})
        shell.send(op="answer", agent=shell.state("asking")["id"], event="allow", scope=scope, **more)
        result = self.answer()
        check(not result.get("isError"), result)
        return shell.state("running")["id"]


def words(result):
    return "\n".join(c["text"] for c in result["content"] if c["type"] == "text")


class Form:
    """One window of the user, and what its app heard."""

    def __init__(self, agent, title, log, window):
        self.agent, self.title, self.log, self.id = agent, title, log, window
        self.at = {m[1]: [int(m[2]), int(m[3])] for m in re.finditer(r"^at (\S+) (\d+) (\d+)$", read(log), re.M)}

    def look(self, window=None):
        seen = self.agent.tool("look", id=window or self.id, picture="never")
        check(not seen.get("isError"), seen)
        return int(re.search(r"rev (\d+)", words(seen))[1])

    def enter(self, *steps, window=None):
        rev = self.look(window)
        return self.agent.tool("input", id=window or self.id, rev=rev, steps=list(steps), picture="never")

    def does(self, *steps, window=None):
        done = self.enter(*steps, window=window)
        check(not done.get("isError"), f"{self.title}: {steps}: {words(done)}")
        return words(done)

    def resumes(self, *steps):
        """The agent goes on once the user has let the app be for a while."""
        done = self.enter(*steps)
        check(done["isError"] and "user_active" in words(done), f"{self.title}: not the user's now: {done}")
        until(lambda: "user_active" not in words(self.enter(*steps)), f"{self.title}: the agent never went on")

    def heard(self, line, times=1):
        until(lambda: read(self.log).splitlines().count(line) >= times,
              lambda: f"{self.title} never heard {line!r}: {read(self.log)[-500:]}")

    def entry(self):
        lines = re.findall(r"^entry (.*)$", read(self.log), re.M)
        return lines[-1] if lines else ""

    def holds(self, text):
        until(lambda: self.entry() == text, lambda: f"{self.title} holds {self.entry()!r}, not {text!r}")


def works(form):
    """Every kind of input reaches the window, while the user types in another."""
    # An agent that copied nothing pastes nothing, whatever the user's clipboard holds.
    form.enter({"click": form.at["entry"]})
    form.enter({"press": "ctrl+v"})
    user = threading.Thread(target=user_types, args=("the user goes on ",))
    user.start()
    form.does({"type": "Agent, 42!"})
    form.holds("Agent, 42!")
    form.enter({"press": "ctrl+a"})
    form.enter({"press": "ctrl+c"})
    user.join()

    def pasted():
        form.enter({"press": "End"})
        form.enter({"press": "ctrl+v"})
        return form.entry() == "Agent, 42!Agent, 42!"

    until(pasted, lambda: f"{form.title} pasted {form.entry()!r}", 5)
    check(SECRET not in read(form.log), "the agent got the user's clipboard")
    check(clipboard() == SECRET, f"the user's clipboard holds {clipboard()!r}")

    form.does({"click": form.at["button"]})
    form.heard("saved")
    form.enter({"click": form.at["menu"]})
    form.enter({"press": "Down"})
    form.enter({"press": "Return"})
    if "item" not in read(form.log).splitlines():
        form.enter({"press": "Return"})
    form.heard("item")
    if scenario != "x11":  # a popover stays open after its button
        form.enter({"press": "Escape"})
    form.enter({"click": form.at["entry"]})
    form.enter({"press": "End"})
    said = form.does({"type": "z"})
    until(lambda: form.entry().endswith("z"), lambda: f"{form.title}: no typing after a menu: {form.entry()!r} {said}")

    said = words(form.enter({"drag": [*form.at["slider-start"], *form.at["slider"]]}))
    until(lambda: re.search(r"^slider ([3-6]\d)$", read(form.log), re.M),
          lambda: f"{form.title}: no drag: {read(form.log)[-300:]} {said}")
    form.enter({"scroll": [*form.at["scroller"], 0, 3]})
    until(lambda: re.search(r"^scrolled [1-9]", read(form.log), re.M), lambda: f"no scroll: {read(form.log)[-300:]}")

    asked = form.does({"click": form.at["opener"]})
    dialog = re.search(rf'opened (\S+) .*"{form.title}-question"', asked)
    check(dialog, asked)
    check(focused() == "user", f"a dialog took the focus: {focused()}")
    until(lambda: not form.agent.tool("look", id=dialog[1], picture="never").get("isError"), "the dialog is out of reach")
    form.enter({"click": [60, 40]}, window=dialog[1])
    form.heard("yes")
    check(focused() == "user", f"the focus went to {focused()}")



def user_shares_the_app(form, screen):
    """In the app the agent works in, the user pastes and copies their own."""

    def click(title, x, y):
        box = next(w for w in windows() if w["title"] == title)
        pointer(screen, "move", box["x"] + x, box["y"] + y, "click", 272)
        until(lambda: focused() == title, f"the user's click gave {title} no focus")

    def chord(key):
        for how, code in (("press", 29), ("tap", KEYS[key]), ("release", 29)):
            compositor("seat-key-test", how, code)

    held = form.entry()
    click(form.title, *form.at["entry"])
    chord("v")
    until(lambda: SECRET in form.entry(), lambda: f"the user pasted {form.entry()!r}")
    check(form.entry().replace(SECRET, "", 1) == held, f"the user pasted {form.entry()!r}")
    copied = form.entry()
    chord("a")
    chord("c")
    until(lambda: clipboard() == copied, lambda: f"the user copied {clipboard()!r}")
    click("user", 300, 300)

    form.enter({"press": "ctrl+a"})
    form.enter({"press": "ctrl+v"})
    form.holds("Agent, 42!")
    form.enter({"press": "ctrl+a"})
    form.enter({"press": "ctrl+c"})
    check(clipboard() == copied, f"the user's clipboard became {clipboard()!r}")


def user_comes_first(form, screen):
    """The user goes on as if alone, and the agent leaves an app they come to."""
    # A window on a workspace the user left goes on.
    compositor("msg", "workspace-switch:2")
    form.does({"click": form.at["button"]})
    form.heard("saved", 1)
    compositor("msg", "workspace-switch:1")
    until(lambda: focused() == "user", "the user's terminal lost the focus")
    # So does one behind another window.
    compositor("msg", "window-toggle-fullscreen")
    form.does({"click": form.at["button"]})
    form.heard("saved", 2)
    compositor("msg", "window-toggle-fullscreen")

    # The user's pointer rests on the shared window: a click gives it back, and a drag would not.
    x, y = middle(form.title)
    pointer(screen, "move", x, y)
    cursor = ("cursor-state", "--json")
    until(lambda: json.loads(compositor(*cursor))["source"] is not None, "the pointer is not over the window")
    before = compositor(*cursor)
    form.does({"click": form.at["button"]})
    form.heard("saved", 3)
    form.enter({"click": form.at["entry"]})
    check(compositor(*cursor) == before, f"the user's cursor changed: {before} {compositor(*cursor)}")
    # A drag goes on under it, and while it moves.
    sliders = len(re.findall(r"^slider ", read(form.log), re.M))
    mover = threading.Thread(target=lambda: [pointer(screen, "move", x + step, y) for step in range(1, 6)])
    mover.start()
    form.does({"drag": [*form.at["slider-start"], *form.at["slider"]]})
    mover.join()
    until(lambda: len(re.findall(r"^slider ", read(form.log), re.M)) > sliders, "the drag moved nothing")
    check(focused() == "user", f"the focus went to {focused()}")

    # In its window the user's click stops the agent for a while; then it works on while they watch.
    pointer(screen, "move", x, y, "click", 272)
    until(lambda: focused() == form.title, "the user's click gave the window no focus")
    form.resumes({"click": form.at["entry"]})
    form.enter({"press": "ctrl+a"})
    form.enter({"press": "ctrl+v"})
    form.does({"type": "watched"})
    form.holds("watched")
    check(SECRET not in read(form.log), "the agent pasted the user's clipboard")
    form.does({"click": form.at["button"]})
    form.heard("saved", 4)
    form.enter({"click": form.at["entry"]})
    form.enter({"press": "End"})
    check(focused() == form.title, f"the focus went to {focused()}")
    # The user's key gets there at once, and the agent's earlier look no longer holds.
    rev = form.look()
    compositor("seat-key-test", "tap", KEYS["q"])
    form.holds("watchedq")
    stale = form.agent.tool("input", id=form.id, rev=rev, steps=[{"type": "no"}], picture="never")
    check(stale["isError"], stale)
    form.resumes({"press": "End"})
    form.does({"type": "z"})
    form.holds("watchedqz")

    for how, key in (("press", 125), ("press", 29), ("tap", 1), ("release", 29), ("release", 125)):
        compositor("seat-key-test", how, key)
    shell.state("paused")
    held = form.agent.tool("input", id=form.id, rev=1, steps=[{"click": form.at["button"]}])
    check(held["isError"] and "paused" in words(held), held)


def accent(picture):
    """How many pixels of a picture have the accent of the agent_mark check, magenta, or a tint of it."""
    raw = subprocess.run(["magick", picture, "-depth", "8", "rgb:-"], capture_output=True, check=True, timeout=20).stdout
    return sum(min(red, blue) > green + 40 for red, green, blue in zip(raw[::3], raw[1::3], raw[2::3]))


def marked(form):
    """The user sees which window is shared and where the agent works; nothing that takes pictures does."""
    output = json.loads(compositor("outputs", "--json"))[0]["name"]
    box = next(w for w in windows() if w["title"] == form.title)

    def on_screen(x, y):
        """`strong`, `thin` or `none`: how much of the accent the display shows at a place."""
        compositor("settle")
        shown = json.loads(compositor("display-pixel", f"{output} {x} {y}", "--json"))
        red, green, blue = shown.get("ok", shown)["rgb"]
        return "strong" if green < 30 and min(red, blue) > 225 else "thin" if min(red, blue) > green + 40 else "none"

    def edge():
        return on_screen(box["x"] - 1, box["y"] + box["h"] // 2)

    def in_screenshot():
        shot = f"{runtime}/mark-shot.png"
        subprocess.run(["grim", shot], env=env, check=True, timeout=20)
        return accent(shot)

    until(lambda: edge() == "thin", lambda: f"the edge of the shared window is {edge()}")
    check(in_screenshot() == 0, "a screenshot shows the edge")

    x, y = form.at["button"]
    form.does({"click": [x, y]})
    until(lambda: edge() == "strong", lambda: f"the edge is {edge()} while the agent works")
    pointer_at = (box["x"] + x + 3, box["y"] + y + 4)
    check(on_screen(*pointer_at) == "strong", f"no pointer at {pointer_at}")
    check(in_screenshot() == 0, "a screenshot shows the agent's pointer")
    seen = form.agent.tool("look", id=form.id, picture="always")
    pictures = [c for c in seen["content"] if c["type"] == "image"]
    check(pictures, "the look has no picture")
    for number, picture in enumerate(pictures):
        path = f"{runtime}/mark-look-{number}"
        with open(path, "wb") as file:
            file.write(base64.b64decode(picture["data"]))
        check(accent(path) == 0, "the agent sees its own mark")

    x, y = form.at["menu"]
    form.enter({"click": [x, y]})
    # In the name's label, where the menu opens.
    label_at = (box["x"] + x + 18, box["y"] + y + 30)
    until(lambda: on_screen(*label_at) == "strong", lambda: f"the open menu covers the agent's name at {label_at}")

    shell.send(op="answer", agent=me, event="pause")
    until(lambda: edge() == "none", "the mark stays while the agent is paused")


def settings(op, **more):
    """What the page in Settings asks the broker."""
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as sock:
        sock.settimeout(20)
        sock.connect(f"{runtime}/andromeda-agentd.sock")
        sock.sendall((json.dumps({"op": op, **more}) + "\n").encode())
        reply = json.loads(sock.makefile("r", encoding="utf-8").readline())
    check(reply["ok"], f"{op}: {reply}")
    return reply["value"]


def kept(form):
    """The user reads what the agent did, without what it typed, and stops it by locking the screen."""
    form.does({"click": form.at["entry"]}, {"type": "geheim"})
    until(lambda: form.entry().endswith("geheim"), "the agent typed nothing")
    session = settings("history")["sessions"][0]
    check(session["live"] and session["scope"] == "windows", session)
    steps = settings("history_session", session=session["session"])["steps"]
    done = [s for s in steps if s["action"] == "window.input"][-1]
    check(done["result"] == "done" and done["title"] == form.title and done["steps"][1] == {"type": 6}, done)
    check(open(done["before"], "rb").read() != open(done["after"], "rb").read(), f"one picture twice: {done}")
    folder = os.path.dirname(done["after"])
    check("geheim" not in read(f"{folder}/steps.jsonl"), "the history has the typed text")

    settings("set_rules", stop_when_locked=True)
    start(os.environ["ANDROMEDA_LOCK_CLIENT"])
    shell.state("paused")
    settings("delete_history")
    check(not os.path.exists(folder), "the history is still there")


try:
    start(broker)
    until(lambda: os.path.exists(f"{runtime}/andromeda-agentd.sock"), "the broker never listened")
    log = f"{runtime}/form-log"
    version, backend = ("3.0", "x11") if scenario == "x11" else ("4.0", "wayland")
    start("python3", os.path.join(os.path.dirname(__file__), "agent_live_form.py"), log, version, "form",
          GDK_BACKEND=backend, GSK_RENDERER="cairo")
    until(lambda: "ready\n" in read(log), "the app never came")
    start("foot", "--title=user", "sh", "-c", f"cat > {typed}")
    until(lambda: focused() == "user", lambda: f"the user's terminal has no focus: {windows()}")
    screen = json.loads(compositor("outputs", "--json"))[0]["logical_size"]
    pointer(screen, "move", *middle("user"))
    subprocess.run(["wl-copy", SECRET], env=env, check=True, timeout=10, **QUIET)
    until(lambda: clipboard() == SECRET, "the user's copy failed")
    shell = Shell()
    agent = Agent()

    me = agent.allow("all")
    listed = words(agent.tool("windows"))
    mine, users = (re.search(rf'^(\S+) .* "{title}" on ', listed, re.M)[1] for title in ("form", "user"))
    shell.send(op="answer", agent=me, event="stop")
    shell.state("none")
    agent.allow("windows", windows=[mine])
    check(agent.tool("look", id=users)["isError"], "the agent sees a window it was not given")
    form = Form(agent, "form", log, mine)
    if scenario == "user":
        user_comes_first(form, screen)
    elif scenario == "mark":
        marked(form)
    elif scenario == "kept":
        kept(form)
    else:
        works(form)
        user_types("done")
        compositor("seat-key-test", "tap", 28)
        until(lambda: read(typed).endswith("\n"), lambda: f"the user's text is {read(typed)!r}")
        check(read(typed) == sentence + "\n", f"the user typed {sentence!r}, the terminal got {read(typed)!r}")
        user_shares_the_app(form, screen)
    print("PASS")
finally:
    for child in children:
        child.kill()
