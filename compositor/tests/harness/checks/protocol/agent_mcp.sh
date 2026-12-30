#!/usr/bin/env bash
# An agent on `mcp` finds a real window, looks at it, reads only what changed, and runs an action; `act` and `state`
# answer a script with JSON and an exit code for each kind of error.
set -euo pipefail

readonly BROKER=${ANDROMEDA_AGENTD:-$ANDROMEDA_REPO/../system/target/debug/andromeda-agent-broker}
if [[ ! -x $BROKER ]]; then
  echo "SKIP: needs andromeda-agent-broker (cargo build -p andromeda-agentd, or ANDROMEDA_AGENTD)"
  exit 0
fi

python3 - "$BROKER" "$ANDROMEDA_RUNTIME_DIR" << 'PY'
import base64
import json
import os
import re
import subprocess
import sys
import time

broker, runtime = sys.argv[1:]
env = {**os.environ, "XDG_RUNTIME_DIR": runtime, "WAYLAND_DISPLAY": "wayland-0"}
env.pop("DBUS_SESSION_BUS_ADDRESS", None)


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


def cli(*args):
    return subprocess.run([broker, *args], env=env, capture_output=True, text=True, timeout=15)


children = []
try:
    check(cli("state").returncode == 5, "without a broker the exit code is not 5")
    children.append(subprocess.Popen([broker], env=env, stdin=subprocess.DEVNULL))
    until(lambda: os.path.exists(f"{runtime}/andromeda-agentd.sock") or None, "the broker never listened")
    fifo = f"{runtime}/mcp-term"
    os.mkfifo(fifo)
    children.append(subprocess.Popen(["foot", "--title=mcp", "sh", "-c", f"printf '\\033[?25l'; cat {fifo}; sleep 120"],
                                     stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
    agent = subprocess.Popen([broker, "mcp"], env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
    children.append(agent)

    def ask(method, **params):
        agent.stdin.write(json.dumps({"jsonrpc": "2.0", "id": 1, "method": method, "params": params}) + "\n")
        agent.stdin.flush()
        return json.loads(agent.stdout.readline())["result"]

    def tool(name, **args):
        return ask("tools/call", name=name, arguments=args)

    opened = ask("initialize", protocolVersion="2025-11-25", capabilities={}, clientInfo={"name": "t", "version": "1"})
    check(opened["protocolVersion"] == "2025-11-25", opened)
    listed = until(lambda: (m := re.search(r'^(\S+) \S+ "mcp"', tool("windows")["content"][0]["text"], re.M)) and m[1],
                   "the agent never saw the window")

    first = tool("look", id=listed, wait_ms=3000)["content"]
    check([c["type"] for c in first] == ["text", "image"], first)
    check(base64.b64decode(first[1]["data"]).startswith(b"\x89PNG"), "not a PNG")
    rev = int(re.match(r"rev (\d+)", first[0]["text"])[1])
    quiet = tool("look", id=listed, since=rev)["content"]
    check(len(quiet) == 1 and "nothing changed" in quiet[0]["text"], quiet)
    with open(fifo, "w") as pipe:
        pipe.write("hello")
        pipe.flush()
        typed = tool("look", id=listed, since=rev, wait_ms=8000)["content"]
    check(len(typed) == 2 and len(typed[1]["data"]) * 4 < len(first[1]["data"]) * 3, "the change was not smaller")

    check("workspace.switch(index: " in tool("actions", query="workspace switch")["content"][0]["text"], "actions")
    failed = tool("act", steps=[{"action": "window.focus", "args": {"id": "w999"}}, {"action": "window.list"}])
    check(failed["isError"] and len(failed["content"]) == 1, failed)

    done = cli("act", "workspace.switch", "--index", "2")
    check(done.returncode == 0, done)
    json.loads(done.stdout)
    focused = until(lambda: next((w for w in json.loads(cli("state", "workspaces").stdout)
                                  if w["focused"] and w["index"] == 2), None), "the workspace did not switch")
    check(focused, focused)
    check(cli("act", "workspace.switch", "--index", "two").returncode == 2, "a word is no index")
    check(cli("act", "window.focus", "--id", "w999").returncode == 3, "an unknown window is not found")

    agent.stdin.close()
    check(agent.wait(5) == 0, "the server did not end with its input")
finally:
    for child in children:
        child.kill()
PY
