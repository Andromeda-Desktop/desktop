"""Socket activation survives a compositor crash (docs/resilience.md R1), without the host user manager:
the test owns the listening socket like andromeda.socket, kills the compositor with SIGSEGV, starts it again on
the same socket, and a client that connected during the gap is served."""

import fcntl
import json
import os
from pathlib import Path
import queue
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time

HELPER = r'''#!PYTHON
import os, sys
from pathlib import Path
name = Path(sys.argv[0]).name
if name == "systemctl" and sys.argv[2:3] == ["import-environment"]:
    with (Path(os.environ["RESTART_ROOT"]) / "imported").open("a") as stream:
        stream.write(os.environ["WAYLAND_DISPLAY"] + "\n")
if name == "systemd-run":
    with (Path(os.environ["RESTART_ROOT"]) / "started").open("a") as stream:
        stream.write("one\n")
    sys.exit(1)
'''


def assert_name_locked(path):
    """libwayland's wl_display_add_socket_auto takes a name only when it can flock <name>.lock."""
    with open(path, "a") as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            return
    raise AssertionError("the adopted socket's name is unlocked: a second compositor would take it")


def own_unit():
    """The systemd unit this process runs in, as the compositor reads it from /proc/self/cgroup."""
    path = next(line[3:] for line in Path("/proc/self/cgroup").read_text().splitlines() if line.startswith("0::"))
    return next((part for part in reversed(path.split("/")) if part.endswith((".service", ".scope"))), "")


PLAIN_CONFIG = """
[general]
xwayland = false
autostart = ["true"]

[output.HEADLESS-1]
workspaces = 2

[effects.preset.tint]
kind = "window"
shader = "tint.glsl"

[effects]
window = "tint"

[[window_rule]]
app_id = "restart.test"
default_floating = true
"""
# As the unit's ExecStopPost gets it from systemd after a crash.
UNIT = Path(__file__).resolve().parents[1] / "data" / "andromeda.service.in"


def after_stop(environment, result):
    line = next(line for line in UNIT.read_text().splitlines() if "andromeda-compositor-crashes" in line)
    script = line.removeprefix("ExecStopPost=/bin/sh -c '").removesuffix("'")
    subprocess.run(["/bin/sh", "-c", script], env=dict(environment, SERVICE_RESULT=result), check=True)


O_CLOEXEC = 0o2000000
E2E = Path(__file__).resolve().parents[2] / "tests" / "e2e"


def wl_sync(sock):
    """wl_display.sync(new_id 2); the reply is wl_callback(2).done."""
    sock.sendall(struct.pack("=III", 1, (12 << 16) | 0, 2))


def await_callback(sock, timeout):
    sock.settimeout(timeout)
    data = b""
    while True:
        chunk = sock.recv(4096)
        assert chunk, "compositor closed the client connection"
        data += chunk
        offset = 0
        while len(data) - offset >= 8:
            obj, word = struct.unpack_from("=II", data, offset)
            if obj == 2 and word & 0xFFFF == 0:
                return
            offset += word >> 16


def read_notify(notify):
    """Reads the notify socket all the time, as systemd does: a container's network namespace queues only 10 datagrams,
    and the compositor's next watchdog ping would block it."""
    messages = queue.Queue()

    def read():
        while True:
            messages.put(notify.recv(128))

    threading.Thread(target=read, daemon=True).start()
    return messages


def await_notify(messages, want, timeout):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            if messages.get(timeout=max(0.01, deadline - time.monotonic())) == want:
                return
        except queue.Empty:
            break
    raise AssertionError(f"no {want!r} within {timeout} s")


def await_line(path, prefix, timeout):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if path.exists() and any(line.startswith(prefix) for line in path.read_text().splitlines()):
            return
        time.sleep(0.02)
    raise AssertionError(f"no '{prefix}' in {path.name} within {timeout} s: {path.read_text() if path.exists() else ''}")


def main(binary, mode):
    with tempfile.TemporaryDirectory(prefix="um-restart.") as directory:
        root = Path(directory)
        (root / "bin").mkdir()
        helper = root / "helper"
        helper.write_text(HELPER.replace("#!PYTHON", "#!" + sys.executable, 1))
        helper.chmod(0o700)
        for name in ("systemctl", "dbus-update-activation-environment", "systemd-run"):
            (root / "bin" / name).symlink_to(helper)
        config = root / "config.toml"
        config.write_text('[general]\nxwayland = false\nautostart = []\n\n[output.HEADLESS-1]\nworkspaces = 2\n')
        if mode == "plain":
            config.write_text(PLAIN_CONFIG)
            (root / "tint.glsl").write_text("vec4 window(vec2 uv) { return andromeda_sample(uv); }\n")

        listener = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        listener.bind(str(root / "wayland-andromeda"))
        listener.listen(16)
        notify_socket = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
        notify_socket.bind(str(root / "notify"))
        notify = read_notify(notify_socket)

        environment = {k: v for k, v in os.environ.items()
                       if k not in ("WAYLAND_DISPLAY", "WAYLAND_SOCKET", "DISPLAY", "ANDROMEDA_SOCKET",
                                    "SYSTEMD_EXEC_PID", "LISTEN_PID", "LISTEN_FDS", "LISTEN_FDNAMES")}
        environment.update(
            PATH=str(root / "bin") + ":" + os.environ["PATH"],
            XDG_RUNTIME_DIR=str(root),
            XDG_CACHE_HOME=str(root / "cache"),
            # Mesa keeps its shader cache where the harness instances keep it: a cold one costs 2 s per start.
            MESA_SHADER_CACHE_DIR=os.environ.get("MESA_SHADER_CACHE_DIR")
            or os.environ.get("XDG_CACHE_HOME", str(Path.home() / ".cache")),
            XDG_STATE_HOME=str(root / "state"),
            DBUS_SESSION_BUS_ADDRESS="unix:path=" + str(root / "no-session-bus"),
            SYSTEMD_BUS_ADDRESS="unix:path=" + str(root / "no-manager-bus"),
            DBUS_SYSTEM_BUS_ADDRESS="unix:path=" + str(root / "no-system-bus"),
            NOTIFY_SOCKET=str(root / "notify"),
            RESTART_ROOT=str(root),
            LISTEN_FDS="1",
            WATCHDOG_USEC="400000",
            # A sleep holds up to 3.5 s for the lock client: the escape must still wait after it.
            ANDROMEDA_LOCK_ESCAPE_MS="6000" if mode == "lock-sleep" else "3000",
            WLR_BACKENDS="headless",
            ANDROMEDA_TEST_SESSION_UNIT=own_unit(),
            WLR_HEADLESS_OUTPUTS="1",
            WLR_LIBINPUT_NO_DEVICES="1",
        )
        # systemd sets these per exec, so the shell sets them to the compositor's own PID.
        # Above 3, so the shell redirect "3<&fd fd<&-" never closes the socket it just moved.
        # The test crashes the compositor on purpose: no core dump (about 1 s each for the debug binary).
        fd = fcntl.fcntl(listener.fileno(), fcntl.F_DUPFD_CLOEXEC, 10)
        # Bash: dash (Ubuntu's /bin/sh) takes only one digit in a redirect.
        command = ["bash", "-c",
                   f'ulimit -c 0; export SYSTEMD_EXEC_PID=$$ LISTEN_PID=$$ WATCHDOG_PID=$$; exec "$@" 3<&{fd} {fd}<&-',
                   "session-restart", str(binary), "-c", str(config),
                   "--trust-binary", str(Path(os.environ["ANDROMEDA_LOCK_CLIENT"]).resolve().parent) + "/"]

        def start(log):
            return subprocess.Popen(command, env=environment, stdout=log, stderr=log, start_new_session=True,
                                    pass_fds=(fd,))

        processes = []
        clients = []
        bus = logind = None
        with (root / "compositor.log").open("w+") as log:
            try:
                if mode != "lock":
                    # A private bus stands in for the system bus, with a fake logind that announces sleep.
                    bus = subprocess.run(["dbus-daemon", f"--config-file={E2E / 'private-bus.conf'}", "--fork",
                                          "--print-address=1", "--print-pid=1"],
                                         capture_output=True, text=True, check=True).stdout.split()
                    environment["DBUS_SYSTEM_BUS_ADDRESS"] = bus[0]
                    # A headless compositor holds no sleep unless a test asks for it.
                    environment["ANDROMEDA_TEST_SLEEP_HOLD"] = "1"
                    logind_log = root / "logind.log"
                    logind = subprocess.Popen([sys.executable, "-I", str(E2E / "fake_logind.py")], text=True,
                                              stdin=subprocess.PIPE, stdout=logind_log.open("w"),
                                              stderr=subprocess.STDOUT, env=environment)
                    await_line(logind_log, "OWNED", 5)
                lock_file = root / "andromeda" / "locked"
                if mode == "lock-sleep":
                    lock_file.parent.mkdir()
                    lock_file.touch()
                processes.append(start(log))
                await_notify(notify, b"READY=1", 10)
                if mode == "socket":
                    # Two pings inside one WATCHDOG_USEC (0.4 s): the timer re-arms at half the interval.
                    await_notify(notify, b"WATCHDOG=1", 1)
                    await_notify(notify, b"WATCHDOG=1", 0.4)
                    # systemd-sleep freezes the compositor, not the user manager: the watchdog pauses across sleep.
                    await_line(logind_log, "INHIBIT sleep delay", 5)
                    logind.stdin.write("sleep\n")
                    logind.stdin.flush()
                    await_notify(notify, b"WATCHDOG_USEC=0", 2)
                    logind.stdin.write("wake\n")
                    logind.stdin.flush()
                    await_notify(notify, b"WATCHDOG_USEC=400000", 2)
                    await_notify(notify, b"WATCHDOG=1", 0.4)
                    deadline = time.monotonic() + 5
                    while logind_log.read_text().count("INHIBIT sleep delay") < 2:
                        assert time.monotonic() < deadline, "no new sleep delay lock after resume"
                        time.sleep(0.02)
                    first = processes[0].pid
                    flags = int(next(line.split()[1] for line in open(f"/proc/{first}/fdinfo/3")
                                     if line.startswith("flags:")), 8)
                    assert flags & O_CLOEXEC, "the listening socket leaks into spawned apps (no FD_CLOEXEC)"
                    assert not (root / "wayland-0").exists(), "the compositor made its own socket"
                    assert (root / "imported").read_text().split() == ["wayland-andromeda"], "WAYLAND_DISPLAY not kept"
                    assert_name_locked(root / "wayland-andromeda.lock")

                    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as client:
                        client.connect(str(root / "wayland-andromeda"))
                        wl_sync(client)
                        await_callback(client, 5)

                    # R6: the window list reaches session.json within about a second of a map. The window sits on workspace 2,
                    # so the restore below must move it off the active workspace 1.
                    ipc_env = dict(environment, ANDROMEDA_SOCKET=str(root / "andromeda-wayland-andromeda.sock"))
                    def ipc(*args):
                        return subprocess.run([str(binary), *args], env=ipc_env, capture_output=True, text=True, timeout=5).stdout
                    # Moving workspace 2 up puts the id ":1" at position 2: the restore must follow the position.
                    ipc("msg", "workspace-switch:2")
                    ipc("msg", "workspace-move-up")
                    ipc("msg", "workspace-switch:2")
                    window_env = {k: v for k, v in environment.items() if not k.startswith(("LISTEN_", "WATCHDOG_"))}
                    window_env.update(WAYLAND_DISPLAY="wayland-andromeda", SEAT_LOG_APP_ID="restart.test")
                    out = (root / "window.log").open("w")
                    clients.append(subprocess.Popen([os.environ["ANDROMEDA_SEAT_LOG_CLIENT"], "key-window"],
                                                    env=window_env, stdout=out, stderr=out))
                    saved = root / "state" / "andromeda" / "session.json"
                    deadline = time.monotonic() + 3
                    while not (saved.exists() and "restart.test" in saved.read_text()):
                        assert time.monotonic() < deadline, "the mapped window never reached session.json"
                        time.sleep(0.05)
                    assert json.loads(saved.read_text())["windows"][0]["app_id"] == "restart.test"
                    assert json.loads(saved.read_text())["windows"][0]["workspace"].endswith(":1"), saved.read_text()

                    os.kill(first, signal.SIGSEGV)
                    processes[0].wait(timeout=10)
                    assert processes[0].returncode != 0, "SIGSEGV must fail the unit so Restart=on-failure applies"

                    # A client in the gap waits in the listen backlog and is served by the next compositor.
                    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as client:
                        client.connect(str(root / "wayland-andromeda"))
                        wl_sync(client)
                        processes.append(start(log))
                        await_notify(notify, b"READY=1", 10)
                        await_callback(client, 5)
                    assert (root / "imported").read_text().split() == ["wayland-andromeda"] * 2
                    assert_name_locked(root / "wayland-andromeda.lock")
                    crash_list = root / "state" / "andromeda" / "session-crash.json"
                    assert crash_list.exists() and "restart.test" in crash_list.read_text(), \
                        "the restart lost the window list from before the crash"

                    # The same app maps again on the restarted compositor: it returns to workspace 2, not the active 1.
                    out = (root / "window-2.log").open("w")
                    clients.append(subprocess.Popen([os.environ["ANDROMEDA_SEAT_LOG_CLIENT"], "key-window"],
                                                    env=window_env, stdout=out, stderr=out))
                    deadline = time.monotonic() + 5
                    while True:
                        listing = json.loads(ipc("windows", "--json") or "[]")
                        placed = [w["workspace"] for w in listing if w.get("app_id") == "restart.test"]
                        if placed:
                            break
                        assert time.monotonic() < deadline, "the restored app never mapped"
                        time.sleep(0.05)
                    assert placed[0].endswith(":2"), f"the restored window opened on {placed[0]}, not its saved workspace 2"

                elif mode == "plain":
                    # The third start in a minute leaves out effects, window rules and start commands, says so to the
                    # shell, and config-reload brings them back.
                    crashes = root / "andromeda-compositor-crashes"
                    ipc_env = dict(environment, ANDROMEDA_SOCKET=str(root / "andromeda-wayland-andromeda.sock"))
                    client_env = {k: v for k, v in environment.items() if not k.startswith(("LISTEN_", "WATCHDOG_"))}
                    client_env.update(WAYLAND_DISPLAY="wayland-andromeda", SEAT_LOG_APP_ID="restart.test")

                    def ipc(*args):
                        return subprocess.run([str(binary), *args], env=ipc_env, capture_output=True, text=True,
                                              timeout=5).stdout

                    def client(argv, name):
                        out = (root / name).open("w")
                        clients.append(subprocess.Popen(argv, env=client_env, stdin=subprocess.PIPE, stdout=out,
                                                        stderr=out))
                        return root / name

                    # Tries to run the start command: through systemd-run, or refused where the test runs in no unit.
                    def started():
                        file = root / "started"
                        tries = len(file.read_text().splitlines()) if file.exists() else 0
                        return tries + (root / "compositor.log").read_text().count("cannot launch application")

                    def await_started(count, message):
                        deadline = time.monotonic() + 5
                        while started() < count and time.monotonic() < deadline:
                            time.sleep(0.05)
                        assert started() == count, message

                    def window():
                        client([os.environ["ANDROMEDA_SEAT_LOG_CLIENT"], "key-window"], f"window-{len(clients)}.log")
                        deadline = time.monotonic() + 5
                        while time.monotonic() < deadline:
                            found = [w for w in json.loads(ipc("windows", "--json") or "[]")
                                     if w.get("app_id") == "restart.test"]
                            if found:
                                clients[-1].kill()
                                clients[-1].wait(timeout=5)
                                return found[0]["floating"], found[0]["window_effect"]["name"]
                            time.sleep(0.05)
                        raise AssertionError("the window never mapped")

                    def crash_and_restart():
                        os.kill(processes[-1].pid, signal.SIGSEGV)
                        processes[-1].wait(timeout=10)
                        after_stop(environment, "signal")
                        processes.append(start(log))
                        await_notify(notify, b"READY=1", 10)

                    before = config.read_bytes()
                    await_started(1, "the start command did not run at the first start")
                    assert window() == (True, "tint"), f"the user's rule and effect do not work: {window()}"
                    crash_and_restart()
                    await_started(2, "one crash already left the start command out")
                    shell_log = client([os.environ["ANDROMEDA_DESKTOP_CLIENT"], "shell-events"], "shell-1.log")
                    await_line(shell_log, "restarted", 5)
                    assert "plain-start" not in shell_log.read_text(), "one crash already gave a plain start"

                    crash_and_restart()
                    shell_log = client([os.environ["ANDROMEDA_DESKTOP_CLIENT"], "shell-events"], "shell-2.log")
                    await_line(shell_log, "action plain-start on", 5)
                    time.sleep(0.3)
                    assert started() == 2, "a plain start ran the start command"
                    floating, effect = window()
                    assert not floating and effect == "", f"a plain start kept a rule or effect: {floating} {effect}"
                    assert ipc("workspaces").count("HEADLESS-1:") == 2, "a plain start lost the screen's settings"
                    # A changed file is read, and stays plain.
                    config.write_bytes(before + b"# changed\n")
                    time.sleep(0.5)
                    assert window() == (False, ""), "a changed file ended the plain start"
                    config.write_bytes(before)
                    ipc("msg", "config-reload")
                    await_line(shell_log, "action plain-start off", 5)
                    time.sleep(0.3)
                    assert window() == (True, "tint"), "the user's settings did not come back"
                    await_started(3, "the start command did not run when the settings came back")

                    after_stop(environment, "oom-kill")
                    assert len(crashes.read_text().splitlines()) == 2, "a kill for memory counted as a crash"
                    after_stop(environment, "success")
                    assert not crashes.exists(), "a clean end did not forget the crashes"
                elif mode == "lock-sleep":
                    # The restarted compositor is in the restart lock when a sleep comes.
                    client_env = {k: v for k, v in environment.items() if not k.startswith(("LISTEN_", "WATCHDOG_"))}
                    client_env.update(WAYLAND_DISPLAY="wayland-andromeda")

                    def tell(line):
                        logind.stdin.write(line + "\n")
                        logind.stdin.flush()

                    def logged(text, count, timeout):
                        deadline = time.monotonic() + timeout
                        while (root / "compositor.log").read_text().count(text) < count:
                            assert time.monotonic() < deadline, f"'{text}' came fewer than {count} times"
                            time.sleep(0.02)

                    await_line(logind_log, "INHIBIT sleep delay", 5)
                    # A lock client that shows during the hold ends it: the sleep does not wait for the late lock.
                    tell("sleep")
                    await_line(logind_log, "SLEEP sent", 2)
                    out = (root / "lock.log").open("w")
                    clients.append(subprocess.Popen([os.environ["ANDROMEDA_LOCK_CLIENT"]], env=client_env,
                                                    stdin=subprocess.PIPE, stdout=out, stderr=out))
                    await_line(root / "lock.log", "locked", 5)
                    logged("ready for sleep", 1, 1)
                    assert "budget nearly spent" not in (root / "compositor.log").read_text(), \
                        "the sleep waited for the late lock although a lock client had shown"
                    tell("wake")
                    logged("sleep ended", 1, 2)
                    clients[-1].stdin.write(b"unlock\n")
                    clients[-1].stdin.flush()
                    await_line(root / "lock.log", "unlocked", 5)
                    assert not lock_file.exists(), "the unlock left the lock file"

                    # Without a lock client the late lock ends the hold, and the escape still ends the session after it.
                    lock_file.touch()
                    os.kill(processes[0].pid, signal.SIGSEGV)
                    processes[0].wait(timeout=10)
                    processes.append(start(log))
                    await_notify(notify, b"READY=1", 10)
                    deadline = time.monotonic() + 5
                    while logind_log.read_text().count("INHIBIT sleep delay") < 3:
                        assert time.monotonic() < deadline, "the restarted compositor took no sleep delay lock"
                        time.sleep(0.02)
                    tell("sleep")
                    logged("ready for sleep", 2, 6)
                    tell("wake")
                    try:
                        assert processes[1].wait(timeout=8) == 0, "the restart lock did not end the session cleanly"
                    except subprocess.TimeoutExpired:
                        raise AssertionError("no lock client came and nothing ended the restart lock after a sleep") from None
                    assert not lock_file.exists(), "the escape left the lock file"

                else:
                    # R3: a crash while locked restarts into the lock; only a lock client's unlock ends it.
                    client_env = {k: v for k, v in environment.items() if not k.startswith(("LISTEN_", "WATCHDOG_"))}
                    client_env.update(WAYLAND_DISPLAY="wayland-andromeda", LOG_LOCK_INPUT="1")

                    def client(argv, name, stdin=None):
                        out = (root / name).open("w")
                        clients.append(subprocess.Popen(argv, env=client_env, stdin=stdin, stdout=out, stderr=out))
                        return root / name

                    lock_log = client([os.environ["ANDROMEDA_LOCK_CLIENT"]], "lock-1.log", subprocess.PIPE)
                    await_line(lock_log, "locked", 5)
                    assert lock_file.exists(), "a confirmed lock wrote no lock file"
                    os.kill(processes[0].pid, signal.SIGSEGV)
                    processes[0].wait(timeout=10)
                    processes.append(start(log))
                    await_notify(notify, b"READY=1", 10)
                    shell_log = client([os.environ["ANDROMEDA_DESKTOP_CLIENT"], "shell-events"], "shell.log", subprocess.PIPE)
                    await_line(shell_log, "relock", 5)
                    # The compositor's runtime marker shows the crash: the first shell to bind hears it once.
                    await_line(shell_log, "restarted", 5)
                    # A headless seat has no keyboard until a virtual one arrives; without it no window gets
                    # keyboard-enter, and the focus checks below would pass for nothing.
                    keyboard = client([os.environ["ANDROMEDA_POINTER_CLIENT"], "1", "1", "keyboard-only", "mod", "none",
                                       "mark", "ready", "pause", "86400000"], "keyboard.log")
                    await_line(keyboard, "ready", 5)
                    window_log = client([os.environ["ANDROMEDA_SEAT_LOG_CLIENT"], "key-window"], "window.log")
                    capture_env = dict(client_env, CAPTURE_PIXELS="1")
                    capture_out = (root / "capture.log").open("w")
                    clients.append(subprocess.Popen([os.environ["ANDROMEDA_CAPTURE_CLIENT"]], env=capture_env,
                                                    stdout=capture_out, stderr=capture_out))
                    capture_log = root / "capture.log"
                    await_line(capture_log, "pixels", 5)
                    time.sleep(0.5)
                    assert "keyboard-enter" not in window_log.read_text(), "a window got focus in the restart lock"
                    frames = [line for line in capture_log.read_text().splitlines() if line.startswith("pixels")]
                    assert all("uniform=1" in line for line in frames), f"the restart lock showed content: {frames}"
                    relock = client([os.environ["ANDROMEDA_LOCK_CLIENT"]], "lock-2.log", subprocess.PIPE)
                    await_line(relock, "locked", 5)
                    await_line(shell_log, "recovered", 5)
                    clients[-1].stdin.write(b"unlock\n")
                    clients[-1].stdin.flush()
                    await_line(relock, "unlocked", 5)
                    await_line(window_log, "keyboard-enter", 5)
                    assert not lock_file.exists(), "the unlock left the lock file"
                    # The control: after the unlock the same capture sees the window, so uniform=1 above meant blank.
                    deadline = time.monotonic() + 5
                    while not capture_log.read_text().splitlines()[-1:] or "uniform=0" not in capture_log.read_text():
                        assert time.monotonic() < deadline, "the capture never showed the window after the unlock"
                        time.sleep(0.05)
                    # The escape must not fire once a lock client took over.
                    time.sleep(3.5)
                    assert processes[1].poll() is None, "the restart-lock escape ended an unlocked session"

                    # Escape: with no lock client after a locked crash the session ends in about 10 s, and unlocked.
                    for c in clients:
                        c.kill()
                    lock_file.touch()
                    os.kill(processes[1].pid, signal.SIGSEGV)
                    processes[1].wait(timeout=10)
                    processes.append(start(log))
                    await_notify(notify, b"READY=1", 10)
                    assert processes[2].wait(timeout=6) == 0, "the restart lock did not end the session cleanly"
                    assert not lock_file.exists(), "the escape left the lock file"

                    # A lock file from another login (a different XDG_SESSION_ID) does not lock a new login.
                    lock_file.write_text("another-login")
                    processes.append(start(log))
                    await_notify(notify, b"READY=1", 10)
                    time.sleep(1.5)
                    assert processes[3].poll() is None, "a stale lock file from another login locked the new session"
                    assert not lock_file.exists(), "the stale lock file stayed"
            except BaseException:
                log.seek(0)
                print(log.read()[-6000:], file=sys.stderr)
                raise
            finally:
                if logind is not None:
                    logind.kill()
                    logind.wait(timeout=5)
                if bus is not None:
                    os.kill(int(bus[1]), signal.SIGTERM)
                for c in clients:
                    if c.poll() is None:
                        c.kill()
                        c.wait(timeout=5)
                for process in processes:
                    if process.poll() is None:
                        os.killpg(process.pid, signal.SIGTERM)
                        try:
                            process.wait(timeout=5)
                        except subprocess.TimeoutExpired:
                            os.killpg(process.pid, signal.SIGKILL)
                            process.wait(timeout=5)
        print({"socket": "a crashed compositor restarts on the same socket; a client from the gap is served",
               "plain": "the third start in a minute is plain, keeps screens, input and shortcuts, and config-reload ends it",
               "lock": "a crash while locked restarts into a blank lock that only a lock client ends",
               "lock-sleep": "a sleep in the restart lock goes on at once with a lock client, and keeps the escape without"
               }[mode])


if __name__ == "__main__":
    main(Path(sys.argv[1]).resolve(), sys.argv[2])
