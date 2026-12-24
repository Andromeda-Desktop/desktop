#!/usr/bin/env python3
"""Runs CMD and, on SIGUSR1, holds its main thread alone for SECONDS in the middle of a loop pass, as a lock that is not
free or a driver that hangs would; the other threads go on. The thread is traced, not signalled, so CMD runs no code of
the test. Exits as CMD does.
  hold_main_thread.py SECONDS CMD..."""

import ctypes
import os
import signal
import subprocess
import sys
import time

PTRACE_SEIZE, PTRACE_INTERRUPT, PTRACE_DETACH = 0x4206, 0x4207, 17
WALL = 0x40000000
WAITS = {"7", "219", "232", "271", "281"}  # poll, a restarted poll, epoll_wait, ppoll, epoll_pwait: between two passes
libc = ctypes.CDLL(None, use_errno=True)
libc.ptrace.argtypes = [ctypes.c_long, ctypes.c_long, ctypes.c_void_p, ctypes.c_void_p]


def ptrace(request, pid):
    if libc.ptrace(request, pid, None, None):
        raise OSError(ctypes.get_errno(), f"ptrace {request:#x}")


def hold(pid, seconds):
    for _ in range(5000):
        ptrace(PTRACE_SEIZE, pid)
        ptrace(PTRACE_INTERRUPT, pid)
        os.waitpid(pid, WALL)
        with open(f"/proc/{pid}/syscall") as file:
            in_pass = file.read().split()[0] not in WAITS
        if in_pass:
            print(f"holding {pid} for {seconds} s", flush=True)
            time.sleep(seconds)
        ptrace(PTRACE_DETACH, pid)
        if in_pass:
            return
        time.sleep(0.001)
    print("the main thread was never seen in a pass", flush=True)


def main():
    asked = []
    signal.signal(signal.SIGUSR1, lambda *_: asked.append(True))
    process = subprocess.Popen(sys.argv[2:])
    signal.signal(signal.SIGTERM, lambda *_: process.terminate())
    while process.poll() is None:
        if asked:
            asked.clear()
            hold(process.pid, float(sys.argv[1]))
        time.sleep(0.05)
    return process.returncode if process.returncode >= 0 else 128 - process.returncode


if __name__ == "__main__":
    sys.exit(main())
