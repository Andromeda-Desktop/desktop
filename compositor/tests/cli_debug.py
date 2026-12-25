#!/usr/bin/env python3
"""`andromeda debug crashes --json` and `debug report` against fixture crash files and fake journal tools."""

import json
import os
import pathlib
import re
import subprocess
import sys
import tempfile
import time

andromeda = sys.argv[1]
now = int(time.time())


def iso(t):
    return time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime(t))


def basic(t):
    return time.strftime("%Y%m%dT%H%M%SZ", time.gmtime(t))


def fail(message, output=""):
    print(f"FAIL: {message}\n{output}", file=sys.stderr)
    sys.exit(1)


with tempfile.TemporaryDirectory() as root:
    root = pathlib.Path(root)
    crashes = root / "state/andromeda/crashes"
    crashes.mkdir(parents=True)
    (crashes / f"andromeda-{basic(now - 1800)}-100.txt").write_text(
        f"component: andromeda\nversion: 0.9.0 (gabc123)\npid: 100\nsignal: SIGSEGV (11)\nfault_address: 0x0\n"
        f"time: {iso(now - 1800)}\nbacktrace:\n"
        "#0 0x7f0000001000 /usr/lib/libc.so.6+0x1000\n"
        "#1 0x55d000002000 /nonexistent/andromeda+0x2a2b\n"
        "#2 0x55d000003000 /nonexistent/andromeda+0x3000\n"
        "log:\n09:59:00.000 I [files] opened /home/asha/Tax return.pdf\n10:00:00.000 E [render] boom\n"
    )
    (crashes / f"andromeda-shell-{basic(now - 600)}-200.txt").write_text(
        f"component: andromeda-shell\nversion: v0.9.0\npid: 200\nsignal: SIGABRT (6)\ntime: {iso(now - 600)}\n"
        "backtrace:\n#0 0x1 /nonexistent/andromeda-shell.so+0x10\nlog:\n"
    )
    (crashes / f"andromeda-system-session-{basic(now - 300)}-400.txt").write_text(
        f"component: andromeda-system-session\nversion: 0.1.0\npid: 400\nsignal: panic\ntime: {iso(now - 300)}\n"
        "message: index out of bounds\nlocation: src/battery.rs:10:5\nbacktrace:\n   0: main\nlog:\n"
    )
    (crashes / f"andromeda-{basic(now - 90000)}-50.txt").write_text(
        f"component: andromeda\nversion: old\npid: 50\nsignal: SIGSEGV (11)\ntime: {iso(now - 90000)}\nbacktrace:\nlog:\n"
    )
    (crashes / f"andromeda-{basic(now - 7200)}-600-freeze.txt").write_text(
        f"component: andromeda\nversion: 0.9.0\npid: 600\nsignal: freeze\ntime: {iso(now - 7200)}\n"
        "message: no answer for 3000 ms: 3000ms:state=D,wchan=dma_fence_default_wait\nbacktrace:\n"
        "#0 0x7f0000001000 /nonexistent/libgbm.so.1+0x1000 gbm_bo_map\n#1 0x1 /nonexistent/andromeda+0x20\n"
        "log:\n09:00:00.000 I [output] commit\nit went on after 5200 ms\n"
    )
    (crashes / f"andromeda-{basic(now - 7100)}-601.txt").write_text(
        f"component: andromeda\nversion: 0.9.0\npid: 601\nsignal: power-off\ntime: {iso(now - 7100)}\n"
        "message: the PC restarted or lost power while it ran\nlog:\n2026-12-23 09:01:00.000 [INF] last line\n"
    )

    logs = root / "cache/andromeda"
    logs.mkdir(parents=True)

    def log_line(t, text):
        return time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(t)) + f".000 [INF] {text}\n"

    (logs / "andromeda.log.1").write_text(log_line(now - 700000, "a line of last week"))
    (logs / "andromeda.log").write_text(
        log_line(now - 7130, "a line before the power cut") + log_line(now - 900, "opened /home/asha/Tax return.pdf")
        + log_line(now - 600, "a line of this session"))

    bin_dir = root / "bin"
    bin_dir.mkdir()
    coredumps = [
        {"time": (now - 600) * 1_000_000, "pid": 200, "sig": 6, "exe": "/usr/bin/andromeda-shell"},
        {"time": (now - 120) * 1_000_000, "pid": 300, "sig": 11, "exe": "/usr/bin/andromeda-linkd"},
        {"time": (now - 100) * 1_000_000, "pid": 301, "sig": 11, "exe": "/usr/bin/firefox"},
    ]
    journal = [
        {"__REALTIME_TIMESTAMP": str((now - 1200) * 1_000_000), "SYSLOG_IDENTIFIER": "andromeda", "PRIORITY": "6",
         "MESSAGE": "10:40:00.000 [\u001b[31mERR\u001b[0m] [\u001b[34mdrm\u001b[0m] page flip failed"},
        {"__REALTIME_TIMESTAMP": str((now - 1100) * 1_000_000), "SYSLOG_IDENTIFIER": "andromeda-shell",
         "PRIORITY": "6", "MESSAGE": "10:41:00.000 [\u001b[33mWRN\u001b[0m] tray slow for /home/asha/Tax return.pdf"},
        {"__REALTIME_TIMESTAMP": str((now - 1000) * 1_000_000), "SYSLOG_IDENTIFIER": "andromeda-shell",
         "PRIORITY": "6", "MESSAGE": "10:42:00.000 [\u001b[32mINF\u001b[0m] ready"},
        {"__REALTIME_TIMESTAMP": str((now - 900) * 1_000_000), "SYSLOG_IDENTIFIER": "andromeda-system",
         "PRIORITY": "4", "MESSAGE": "[WARN andromeda_system::battery] cell imbalance"},
    ]
    (root / "coredumps.json").write_text(json.dumps(coredumps))
    (root / "journal.json").write_text("".join(json.dumps(entry) + "\n" for entry in journal))
    fakes = {
        "coredumpctl": f"echo \"$@\" >> '{root}/coredumpctl.args'; cat '{root}/coredumps.json'",
        "journalctl": f"echo \"$@\" >> '{root}/journalctl.args'; case \"$*\" in *--list-boots*) echo ' 0 boot';; "
                      f"*) cat '{root}/journal.json';; esac",
        "systemctl": 'case "$1" in --user) printf "andromeda.service loaded active running A\\n'
        'andromeda-shell.service loaded failed failed S\\n";; esac',
        "pacman": "exit 1",
        "dpkg": "exit 1",
        "andromeda-shell": "echo 'andromeda-shell v0.9.0'",
    }
    for name, body in fakes.items():
        path = bin_dir / name
        path.write_text(f"#!/bin/sh\n{body}\n")
        path.chmod(0o755)

    env = dict(os.environ, XDG_STATE_HOME=str(root / "state"), XDG_CONFIG_HOME=str(root / "config"),
               XDG_CACHE_HOME=str(root / "cache"),
               HOME=str(root), PATH=f"{bin_dir}:{os.environ.get('PATH', '/usr/bin')}")

    def run(*args):
        return subprocess.run([andromeda, "debug", *args], env=env, capture_output=True, text=True, timeout=60)

    out = run("crashes", "--json", "--since", "1d")
    if out.returncode != 0:
        fail(f"debug crashes exit {out.returncode}", out.stderr)
    entries = json.loads(out.stdout)
    by_pid = {e["pid"]: e for e in entries if e["pid"] in (100, 200, 300, 400, 50, 301)}
    if sorted(by_pid) != [100, 200, 300, 400]:
        fail(f"pids {sorted(by_pid)}", out.stdout)
    if [e["pid"] for e in entries].count(200) != 1 or not by_pid[200]["coredump"]:
        fail("shell crash file and core dump not merged", out.stdout)
    compositor = by_pid[100]
    if (compositor["signal"], compositor["version"], compositor["top_frame"]) != (
            "SIGSEGV", "0.9.0 (gabc123)", "andromeda+0x2a2a"):
        fail("compositor crash fields", out.stdout)
    if by_pid[300]["component"] != "andromeda-linkd" or by_pid[300]["signal"] != "SIGSEGV":
        fail("core-dump-only crash", out.stdout)
    if not by_pid[400]["top_frame"].startswith("src/battery.rs:10:5: index out of bounds"):
        fail("panic location", out.stdout)
    ended = {e["pid"]: (e["signal"], e["top_frame"]) for e in entries if e["pid"] in (600, 601)}
    if ended.get(601) != ("power-off", "the PC restarted or lost power while it ran"):
        fail("a run that a power cut ended", out.stdout)
    if ended.get(600) != (
            "freeze", "libgbm.so.1+0x1000: no answer for 3000 ms: 3000ms:state=D,wchan=dma_fence_default_wait"):
        fail("a freeze", out.stdout)

    if run("crashes", "--since", "soon").returncode != 2:
        fail("bad duration is not a usage error")

    out = run("report", "--since", "1h")
    lines = out.stdout.splitlines()
    if out.returncode != 1:
        fail(f"report exit {out.returncode}", out.stdout + out.stderr)
    if len(lines) > 40:
        fail(f"report has {len(lines)} lines", out.stdout)
    if not (lines[0].startswith("first failure: ") and "andromeda SIGSEGV at andromeda+0x2a2a" in lines[0]):
        fail("first line does not name the compositor crash", out.stdout)
    for expected in ("version  andromeda-shell  andromeda-shell v0.9.0", "units: 1 running, 1 failed: andromeda-shell.service",
                     "andromeda error [drm] page flip failed", "crashes: 4"):
        if not any(expected in line for line in lines):
            fail(f"report lacks '{expected}'", out.stdout)
    report = pathlib.Path(lines[-1].removeprefix("full report: ")).read_text()
    for expected in ("== Summary ==", "tray slow", f"--- andromeda-{basic(now - 1800)}-100.txt\ncomponent: andromeda",
                     "#1 0x55d000002000 /nonexistent/andromeda+0x2a2b\n#2", "\nlog:\n09:59", "[render] boom", "== Services ==", "a line of this session"):
        if expected not in report:
            fail(f"the report file lacks '{expected}'", report)
    if "a line of last week" in report or "lost power" in report:
        fail("the report file holds more than its hour", report)

    # A line of a service or of an older version that logged the path as it is.
    if "Tax" in out.stdout + report:
        fail("the report names a file of the user", report)

    # Of one moment, from before the last restart: that run's report and log lines, not the newest ones.
    saved = root / "out/report.txt"
    out = run("report", "--at", str(now - 7100), "--file", str(saved))
    report = saved.read_text()
    if "the PC restarted or lost power while it ran" not in report or "a line before the power cut" not in report:
        fail("a report of an earlier moment", report)
    if "[render] boom" in report or "a line of this session" in report:
        fail("a report of an earlier moment holds the newest lines", report)
    # Without an end the journal hands over every line since that moment: seconds, on a PC that ran for weeks.
    asked = {name: (root / f"{name}.args").read_text().splitlines() for name in ("journalctl", "coredumpctl")}
    for name, calls in asked.items():
        call = [args for args in calls if "--since=" in args][-1]
        if not re.search(r" --until=@\d+", call) or int(re.search(r"--until=@(\d+)", call)[1]) > now - 6000:
            fail(f"a report of an earlier moment asks {name} for everything since", call)
    if run("report", "--at", "noon").returncode != 2:
        fail("a bad time is not a usage error")

    out = run("log", "shell", "--since", "1h")
    if out.returncode != 0 or "andromeda-shell warn tray slow" not in out.stdout or "ready" in out.stdout:
        fail("debug log shell", out.stdout + out.stderr)
    if " -p warning " not in (root / "journalctl.args").read_text().splitlines()[-1] + " ":
        fail("debug log does not filter with journalctl -p warning", (root / "journalctl.args").read_text())
    if "andromeda-system warn cell imbalance" not in out.stdout:
        fail("priority-4 Rust line not shown at warn without its prefix", out.stdout)

print("ok")
