"""Exercise native session readiness without contacting the host user manager."""

import json
import os
from pathlib import Path
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import time


HELPER = r'''#!PYTHON
import json
import os
from pathlib import Path
import socket
import sys

root = Path(os.environ["READINESS_ROOT"])
def record(event):
    with (root / "events").open("a") as stream:
        stream.write(event + "\n")

name = Path(sys.argv[0]).name
args = sys.argv[1:]
if name == "systemctl":
    assert args[:1] == ["--user"], args
    if args[1:] == ["show-environment"]:
        sys.exit(0)
    assert "NOTIFY_SOCKET" not in os.environ
    assert os.environ["WAYLAND_DISPLAY"] == "wayland-0"
    assert os.environ["XDG_CURRENT_DESKTOP"] == "andromeda"
    if args[1] == "import-environment":
        record("systemd-imported")
    elif args[1:] == ["set-environment", "ANDROMEDA_READINESS_TEST=configured"]:
        record("configured-imported")
    elif args[1:] == ["start", "--no-block", "andromeda-shell.service"]:
        attempts = (root / "events").read_text().splitlines().count("shell")
        record("shell")
        if attempts < int(os.environ["READINESS_SHELL_FAILURES"]):
            sys.exit(1)
    elif args[1:] == ["start", "--no-block", "andromeda-lock.service"]:
        record("lock")
    elif args[1:] == ["start", "--no-block", "andromeda-session.target"] and os.environ["READINESS_MANAGED"] == "false":
        record("target")
    else:
        raise AssertionError("unexpected manager command: " + repr(args))
elif name == "dbus-update-activation-environment":
    assert "NOTIFY_SOCKET" not in os.environ
    assert "ANDROMEDA_READINESS_TEST" not in os.environ
    record("dbus-waiting")
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as gate:
        gate.connect(str(root / "import-gate"))
        gate.sendall(b"waiting")
        if gate.recv(16) != b"release":
            sys.exit(1)
    record("dbus-imported")
elif name == "systemd-run":
    raise AssertionError("readiness must not launch a managed application before reporting ready")
elif name in ("startup", "autostart"):
    assert os.environ["ANDROMEDA_READINESS_TEST"] == "configured"
    assert "NOTIFY_SOCKET" not in os.environ
    assert "dbus-imported" in (root / "events").read_text().splitlines(), "autostart preceded environment import"
    record(name)
else:
    raise AssertionError(name)
'''


def own_unit():
    """The systemd unit this process runs in, as the compositor reads it from /proc/self/cgroup."""
    path = next(line[3:] for line in Path("/proc/self/cgroup").read_text().splitlines() if line.startswith("0::"))
    return next((part for part in reversed(path.split("/")) if part.endswith((".service", ".scope"))), "")


def events(root):
    path = root / "events"
    return path.read_text().splitlines() if path.exists() else []


def expect_no_readiness(notify, message):
    notify.settimeout(0.25)
    try:
        packet = notify.recv(128)
    except socket.timeout:
        return
    raise AssertionError(f"{message}: {packet!r}")


def check(binary, abstract=False, fail_import=False, managed=True, shell_failures=0):
    with tempfile.TemporaryDirectory(prefix="um-ready.") as directory:
        root = Path(directory)
        (root / "bin").mkdir()
        helper = root / "helper"
        helper.write_text(HELPER.replace("#!PYTHON", "#!" + sys.executable, 1))
        helper.chmod(0o700)
        for name in ("systemctl", "dbus-update-activation-environment", "systemd-run", "startup", "autostart"):
            (root / "bin" / name).symlink_to(helper)
        config = root / "config.toml"
        config.write_text(
            '[general]\nxwayland = false\n'
            f'autostart = {json.dumps([] if managed else [str(root / "bin" / "autostart")])}\n'
            '[environment]\nANDROMEDA_READINESS_TEST = "configured"\n'
        )

        with socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM) as notify, \
                socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as gate:
            notify.setsockopt(socket.SOL_SOCKET, socket.SO_PASSCRED, 1)
            notify_name = str(root / "notify")
            if abstract:
                notify_name = "@" + root.name
            notify.bind("\0" + notify_name[1:] if abstract else notify_name)
            gate.bind(str(root / "import-gate"))
            gate.listen(1)
            gate.settimeout(10)
            environment = os.environ.copy()
            for name in ("WAYLAND_DISPLAY", "WAYLAND_SOCKET", "DISPLAY", "ANDROMEDA_SOCKET",
                         "XDG_CURRENT_DESKTOP", "XDG_SESSION_DESKTOP", "XDG_SESSION_TYPE",
                         "ANDROMEDA_READINESS_TEST", "SYSTEMD_EXEC_PID"):
                environment.pop(name, None)
            environment.update(
                PATH=str(root / "bin") + ":" + os.environ["PATH"],
                XDG_RUNTIME_DIR=str(root),
                XDG_CACHE_HOME=str(root / "cache"),
                # Mesa keeps its shader cache where the harness instances keep it: a cold one costs 2 s per start.
                MESA_SHADER_CACHE_DIR=os.environ.get("MESA_SHADER_CACHE_DIR")
                or os.environ.get("XDG_CACHE_HOME", str(Path.home() / ".cache")),
                DBUS_SESSION_BUS_ADDRESS="unix:path=" + str(root / "no-session-bus"),
                SYSTEMD_BUS_ADDRESS="unix:path=" + str(root / "no-manager-bus"),
                DBUS_SYSTEM_BUS_ADDRESS="unix:path=" + str(root / "no-system-bus"),
                NOTIFY_SOCKET=notify_name,
                READINESS_ROOT=str(root),
                READINESS_MANAGED="true" if managed else "false",
                READINESS_SHELL_FAILURES=str(shell_failures),
                WLR_BACKENDS="headless",
                ANDROMEDA_TEST_SESSION_UNIT=own_unit(),
                WLR_HEADLESS_OUTPUTS="1",
                WLR_LIBINPUT_NO_DEVICES="1",
            )
            with (root / "compositor.log").open("w+") as log:
                command = [str(binary), "-c", str(config)]
                if managed:
                    command = ["/bin/sh", "-c", 'export SYSTEMD_EXEC_PID=$$; exec "$@"',
                               "session-readiness", *command]
                else:
                    command += ["-s", str(root / "bin" / "startup")]
                process = subprocess.Popen(
                    command,
                    env=environment, stdout=log, stderr=log, start_new_session=True,
                )
                expect_failure = fail_import or (managed and shell_failures >= 2)
                try:
                    connection, _ = gate.accept()
                    with connection:
                        connection.settimeout(5)
                        assert connection.recv(16) == b"waiting"
                        assert events(root) == ["systemd-imported", "configured-imported", "dbus-waiting"]
                        expect_no_readiness(notify, "readiness preceded environment import")
                        assert "startup" not in events(root) and "autostart" not in events(root)
                        connection.sendall(b"fail" if fail_import else b"release")
                    if expect_failure:
                        assert process.wait(timeout=10) != 0, "failed managed setup accepted"
                        expect_no_readiness(notify, "readiness reported after failed managed setup")
                        assert "autostart" not in events(root) and "lock" not in events(root)
                        assert events(root).count("shell") == (0 if fail_import else 2)
                        if shell_failures:
                            log.seek(0)
                            assert "failed to queue andromeda-shell.service" in log.read()
                    elif managed:
                        notify.settimeout(10)
                        packet, credentials, _, _ = notify.recvmsg(128, socket.CMSG_SPACE(12))
                        assert packet == b"READY=1", packet
                        sender = next(struct.unpack("3i", data)[0] for level, kind, data in credentials
                                      if level == socket.SOL_SOCKET and kind == socket.SCM_CREDENTIALS)
                        assert sender == process.pid, "readiness must come from the compositor"
                        queued = ["dbus-imported"] + ["shell"] * (shell_failures + 1) + ["lock"]
                        assert events(root)[-len(queued):] == queued
                    else:
                        deadline = time.monotonic() + 5
                        while not {"startup", "autostart"}.issubset(events(root)):
                            assert process.poll() is None, "compositor exited before autostart"
                            assert time.monotonic() < deadline, "autostart did not run after readiness"
                            time.sleep(0.01)
                        assert events(root)[-5:-2] == ["shell", "lock", "target"]
                        assert sorted(events(root)[-2:]) == ["autostart", "startup"]
                        expect_no_readiness(notify, "unmanaged compositor used an inherited notification socket")
                except BaseException:
                    log.seek(0)
                    print(log.read(), file=sys.stderr)
                    raise
                finally:
                    if process.poll() is None:
                        os.killpg(process.pid, signal.SIGTERM)
                        try:
                            process.wait(timeout=5)
                        except subprocess.TimeoutExpired:
                            os.killpg(process.pid, signal.SIGKILL)
                            process.wait(timeout=5)
                        if not expect_failure:
                            assert process.returncode == 0, "private compositor did not shut down cleanly"


if __name__ == "__main__":
    binary = Path(sys.argv[1]).resolve()
    check(binary)
    check(binary, abstract=True)
    check(binary, fail_import=True)
    check(binary, shell_failures=1)
    check(binary, shell_failures=2)
    check(binary, managed=False)
    print("environment import and managed Shell submission gate readiness; a transient refusal is retried once")
