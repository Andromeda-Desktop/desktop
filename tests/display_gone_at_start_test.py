"""What the shell, the lock process and the portal make of a display that goes away while they start: it is no crash.
They exit with 75, which their units tell from a crash, say so in the log and leave no crash report. A protocol error
stays a crash."""

import os
from pathlib import Path
import socket
import struct
import subprocess
import sys
import tempfile
import threading

GONE = 75
SYNC = 0
DISPLAY = 1


def message(target, opcode, body):
    return struct.pack("<IHH", target, opcode, 8 + len(body)) + body


def answer_syncs(client, count):
    """Answers the first `count` round trips and returns when the next one arrives."""
    data = b""
    while True:
        while len(data) >= 8:
            target, opcode, size = struct.unpack_from("<IHH", data)
            if len(data) < size:
                break
            body, data = data[8:size], data[size:]
            if (target, opcode) != (DISPLAY, SYNC):
                continue
            if count == 0:
                return
            count -= 1
            callback = struct.unpack("<I", body)[0]
            client.sendall(message(callback, 0, struct.pack("<I", 1)) + message(DISPLAY, 1, struct.pack("<I", callback)))
        chunk = client.recv(4096)
        if not chunk:
            return
        data += chunk


def protocol_error(client):
    answer_syncs(client, 0)
    text = b"made up\0"
    client.sendall(message(DISPLAY, 0, struct.pack("<III", DISPLAY, 0, len(text)) + text))
    # The graphics driver's thread can take the error while the main thread waits: only the close wakes that one.
    client.settimeout(1)
    while client.recv(4096):
        pass


CASES = {
    "ended session": ("ended", GONE),
    "no socket": (None, GONE),
    "refused": ("refuse", GONE),
    "closed at once": (lambda client: None, GONE),
    "closed in the first round trip": (lambda client: answer_syncs(client, 0), GONE),
    "closed in the second round trip": (lambda client: answer_syncs(client, 1), GONE),
    "protocol error": (protocol_error, 1),
}


def serve(listener, behave):
    while True:
        try:
            client, _ = listener.accept()
        except OSError:
            return
        with client:
            try:
                behave(client)
            except OSError:
                pass


def start(program, arguments, behave):
    """The exit codes of two starts in the same home, their output and the crash reports they leave."""
    with tempfile.TemporaryDirectory() as root:
        root = Path(root)
        runtime = root / "run"
        runtime.mkdir(mode=0o700)
        environment = {
            "PATH": os.environ["PATH"],
            "HOME": str(root),
            "XDG_RUNTIME_DIR": str(runtime),
            "XDG_STATE_HOME": str(root / "state"),
            "XDG_CURRENT_DESKTOP": "Andromeda",
            "ANDROMEDA_SOCKET": str(runtime / "no-compositor.sock"),
            "DBUS_SESSION_BUS_ADDRESS": f"unix:path={runtime}/no-bus",
            "DBUS_SYSTEM_BUS_ADDRESS": f"unix:path={runtime}/no-bus",
            "WAYLAND_DISPLAY": "wayland-test",
        }
        for name in ("LD_LIBRARY_PATH", "ASAN_OPTIONS", "UBSAN_OPTIONS"):
            if name in os.environ:
                environment[name] = os.environ[name]
        listener = None
        if behave == "ended":
            # start-andromeda takes these out of the user manager when the session ends.
            for name in ("WAYLAND_DISPLAY", "ANDROMEDA_SOCKET", "XDG_CURRENT_DESKTOP"):
                del environment[name]
        elif behave is not None:
            listener = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            listener.bind(str(runtime / "wayland-test"))
            if behave == "refuse":
                listener.close()
            else:
                listener.listen()
                threading.Thread(target=serve, args=(listener, behave), daemon=True).start()
        try:
            runs = [
                subprocess.run([program, *arguments], env=environment, capture_output=True, text=True, timeout=30)
                for _ in range(2)
            ]
        finally:
            if listener is not None:
                listener.close()
        reports = [path.name for path in (root / "state/andromeda/crashes").glob("*.txt")]
        return [run.returncode for run in runs], runs[0].stdout + runs[0].stderr, reports


def main():
    program = sys.argv[1]
    failures = 0
    for arguments in ([], *([mode] for mode in sys.argv[2:])):
        for name, (behave, expected) in CASES.items():
            codes, output, reports = start(program, arguments, behave)
            faults = []
            if codes != [expected, expected]:
                faults.append(f"exit codes {codes}, expected {expected}")
            if expected == GONE and reports:
                faults.append(f"crash reports {reports}")
            wanted = "the compositor closed the display" if callable(behave) else "no compositor answers"
            if expected == GONE and wanted not in output:
                faults.append(f"no line in the log with: {wanted}")
            if faults:
                failures += 1
                label = " ".join([Path(program).name, *arguments])
                print(f"FAIL {label}, {name}: {'; '.join(faults)}\n{output[-1500:]}", file=sys.stderr)
    return 1 if failures else 0


sys.exit(main())
