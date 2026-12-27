#!/usr/bin/env bash
# harness: outputs=1
# A client that ends while its settle still waits is dropped at once: the hangup of its socket once woke the main loop
# on every turn, and one core stayed busy until the wait ran out. A client that only closed its sending half still gets
# its reply.
set -euo pipefail

source "$ANDROMEDA_HARNESS_LIB"

foot --title="ipc-stopped" sh -c 'sleep 120' > /dev/null 2>&1 &
CLIENT_PID=$!
await_count 1
"$ANDROMEDA" settle

# A stopped window never answers its configure, so settle waits on it.
kill -STOP "$CLIENT_PID"
"$ANDROMEDA" msg window-toggle-fullscreen > /dev/null

python3 - "$ANDROMEDA_SOCKET" "$CLIENT_PID" << 'PY'
import os
import signal
import socket
import struct
import sys
import time

socket_path, window_pid = sys.argv[1], int(sys.argv[2])


def connect():
    client = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    client.connect(socket_path)
    return client


def cpu_seconds(pid):
    with open(f"/proc/{pid}/stat") as stat:
        fields = stat.read().rsplit(")", 1)[1].split()
    return (int(fields[11]) + int(fields[12])) / os.sysconf("SC_CLK_TCK")


half = connect()
compositor = struct.unpack("3i", half.getsockopt(socket.SOL_SOCKET, socket.SO_PEERCRED, 12))[0]
half.sendall(b'{"cmd":"settle"}\n')
half.shutdown(socket.SHUT_WR)

gone = connect()
gone.sendall(b'{"cmd":"settle"}\n')
half.settimeout(0.5)
try:
    raise SystemExit(f"settle answered while a window owed its configure: {half.recv(4096)!r}")
except socket.timeout:
    pass
gone.close()

before = cpu_seconds(compositor)
time.sleep(1)
used = cpu_seconds(compositor) - before
if used > 0.5:
    raise SystemExit(f"the compositor used {used:.2f} s of processor time in the second after a waiting client left")

os.kill(window_pid, signal.SIGCONT)
half.settimeout(5)
reply = half.recv(4096)
if b'"ok"' not in reply:
    raise SystemExit(f"a client that closed only its sending half got no settle reply: {reply!r}")
PY
echo "a waiting client that left costs nothing, and one that only stopped sending still gets its reply"
