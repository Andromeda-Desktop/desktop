#!/usr/bin/env python3
# SleepWatch (tests/unit/sleep_watch_child.cpp, argv[1]) against a mock logind and a mock System1 Login on a private
# bus (run under dbus-run-session). Without System1 it holds its own logind delay lock until ready() or the late
# callback; with System1 it calls HoldSleep, drops the own lock, follows only System1's PrepareForSleep(true) and
# answers SleepReady; when System1 goes, the own lock comes back. A sleep's end counts from either relay, and a System1
# that leaves or comes back during a sleep makes the watch read logind's PreparingForSleep: System1 restarting at
# resume once left the session in its sleep phase, refusing every unlock (incident 2026-12-17).
import os
import subprocess
import sys
import time

import dbus
import dbus.mainloop.glib
import dbus.service
from gi.repository import GLib

LOGIND = "org.freedesktop.login1"
MANAGER = "org.freedesktop.login1.Manager"
SYSTEM1 = "org.andromeda.System1"
LOGIN = "org.andromeda.System1.Login"
# Budgets: the child's late callback runs 1 s before the hold budget ends, so 0.2 s after PrepareForSleep(true).
LOGIND_DELAY_MAX_US = 1_700_000
SYSTEM1_BUDGET_US = 1_200_000
LATE_S = 0.2
# sleep_watch.cpp's kDarkenLimitMs.
DARKEN_LIMIT_S = 0.5
# sleep_watch.cpp's kStalledMs.
STALLED_S = 1.0

seen = {"inhibit": 0, "released": 0, "get": 0, "ready": 0, "preparing": 0}
# logind's PreparingForSleep property.
preparing = [False]
holds = []
lines = []


def fail(what):
    print(f"FAIL: {what}\nchild: {lines}\ncounts: {seen} holds: {holds}", file=sys.stderr)
    sys.exit(1)


def released(fd, _condition):
    seen["released"] += 1
    os.close(fd)
    return False


class Logind(dbus.service.Object):
    @dbus.service.method(MANAGER, in_signature="ssss", out_signature="h")
    def Inhibit(self, what, who, why, mode):
        if (what, mode) != ("sleep", "delay"):
            fail(f"Inhibit {what} {mode}")
        read, write = os.pipe()
        GLib.io_add_watch(write, GLib.PRIORITY_DEFAULT, GLib.IO_ERR, released)
        seen["inhibit"] += 1
        fd = dbus.types.UnixFd(read)
        os.close(read)
        return fd

    @dbus.service.method("org.freedesktop.DBus.Properties", in_signature="ss", out_signature="v")
    def Get(self, interface, name):
        if name == "PreparingForSleep":
            seen["preparing"] += 1
            return dbus.Boolean(preparing[0], variant_level=1)
        seen["get"] += 1
        return dbus.UInt64(LOGIND_DELAY_MAX_US, variant_level=1)

    @dbus.service.signal(MANAGER, signature="b")
    def PrepareForSleep(self, start):
        pass


class Login(dbus.service.Object):
    @dbus.service.method(LOGIN, out_signature="t", sender_keyword="sender")
    def HoldSleep(self, sender=None):
        holds.append(sender)
        return dbus.UInt64(SYSTEM1_BUDGET_US)

    @dbus.service.method(LOGIN, in_signature="")
    def SleepReady(self):
        seen["ready"] += 1

    @dbus.service.signal(LOGIN, signature="b")
    def PrepareForSleep(self, start):
        pass


def on_output(fd, _condition):
    data = os.read(fd, 4096)
    lines.extend(data.decode().split())
    return bool(data)


def wait(predicate, what, timeout=3.0):
    end = time.monotonic() + timeout
    while not predicate():
        if time.monotonic() > end:
            fail(what)
        GLib.MainContext.default().iteration(True)


def settle(seconds):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        GLib.MainContext.default().iteration(True)


def said(word):
    return " ".join(lines).count(word)


dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
bus = dbus.SessionBus()
logind_name = dbus.service.BusName(LOGIND, bus)
logind = Logind(bus, "/org/freedesktop/login1")
login = Login(bus, "/org/andromeda/System1/Login")
GLib.timeout_add(10, lambda: True)

env = dict(os.environ, DBUS_SYSTEM_BUS_ADDRESS=os.environ["DBUS_SESSION_BUS_ADDRESS"])
child = subprocess.Popen([sys.argv[1]], stdin=subprocess.PIPE, stdout=subprocess.PIPE, env=env)
GLib.io_add_watch(child.stdout.fileno(), GLib.PRIORITY_DEFAULT, GLib.IO_IN | GLib.IO_HUP, on_output)


def tell(word):
    child.stdin.write(word.encode() + b"\n")
    child.stdin.flush()


def tell_ready():
    tell("ready")


try:
    # No System1: the own logind delay lock holds each sleep until ready().
    wait(lambda: seen["inhibit"] == 1 and seen["get"] == 1, "no own delay lock without System1")
    logind.PrepareForSleep(True)
    wait(lambda: said("sleeping 1") == 1, "PrepareForSleep(true) not followed")
    settle(LATE_S / 2)
    if seen["released"] != 0:
        fail("the own lock ended before ready()")
    tell_ready()
    wait(lambda: seen["released"] == 1, "ready() kept the own lock")
    logind.PrepareForSleep(False)
    wait(lambda: said("sleeping 0") == 1 and seen["inhibit"] == 2, "no new own lock after resume")
    start = time.monotonic()
    logind.PrepareForSleep(True)
    wait(lambda: said("late") == 1 and seen["released"] == 2, "no late callback at the logind budget")
    if not LATE_S * 0.75 <= time.monotonic() - start <= LATE_S + 0.4:
        fail(f"late after {time.monotonic() - start:.2f} s, wanted {LATE_S} s")
    logind.PrepareForSleep(False)
    wait(lambda: seen["inhibit"] == 3, "no own lock after the second resume")

    # System1 appears: HoldSleep replaces the own lock; logind's own signal no longer counts.
    system1_name = dbus.service.BusName(SYSTEM1, bus)
    wait(lambda: len(holds) == 1 and seen["released"] == 3, "System1 did not replace the own lock")
    sleeps = said("sleeping 1")
    logind.PrepareForSleep(True)
    settle(LATE_S)
    if said("sleeping 1") != sleeps:
        fail("logind's PrepareForSleep counted while System1 holds sleep")
    login.PrepareForSleep(True)
    wait(lambda: said("sleeping 1") == sleeps + 1, "System1's PrepareForSleep not followed")
    settle(LATE_S / 2)
    if seen["ready"] != 0:
        fail("SleepReady before ready()")
    tell_ready()
    wait(lambda: seen["ready"] == 1, "ready() sent no SleepReady")
    login.PrepareForSleep(False)
    wait(lambda: said("sleeping 0") == 3, "System1's resume not followed")
    start = time.monotonic()
    login.PrepareForSleep(True)
    wait(lambda: said("late") == 2 and seen["ready"] == 2, "no late SleepReady at System1's budget")
    if not LATE_S * 0.75 <= time.monotonic() - start <= LATE_S + 0.4:
        fail(f"late after {time.monotonic() - start:.2f} s, wanted {LATE_S} s")
    if seen["inhibit"] != 3:
        fail("an own lock while System1 holds sleep")
    login.PrepareForSleep(False)
    wait(lambda: said("sleeping 0") == 4, "System1's second resume not followed")

    # A driver hangs in its resume: System1 wakes the session, and only logind's end means that every driver is back.
    resumes = said("resumed")
    settle(LATE_S)
    if said("resumed") != resumes:
        fail("System1's early end counted as the end of the system's resume")
    stalls = said("stalled")
    wait(lambda: said("stalled") == stalls + 1, "a resume that does not end was not reported as stalled")
    logind.PrepareForSleep(False)
    wait(lambda: said("resumed") == resumes + 1, "logind's end after System1's was dropped")
    settle(STALLED_S * 1.2)
    if said("stalled") != stalls + 1:
        fail("a stall reported after the resume ended")
    if said("sleeping 0") != 4:
        fail("one sleep woke the session twice")

    # System1 goes: the own lock comes back.
    bus.release_name(SYSTEM1)
    wait(lambda: seen["inhibit"] == 4, "no own lock after System1 left")
    if seen["preparing"] != 1:
        fail("PreparingForSleep not read once, when System1 took the hold")

    # The 2026-12-17 resume: logind's end arrives while System1 relays, and System1 restarts before relaying its own.
    bus.request_name(SYSTEM1)
    wait(lambda: len(holds) == 2 and seen["released"] == 4, "System1 did not come back")
    wakes = said("sleeping 0")
    preparing[0] = True
    logind.PrepareForSleep(True)
    login.PrepareForSleep(True)
    wait(lambda: said("sleeping 1") == sleeps + 3, "System1's PrepareForSleep not followed after it came back")
    tell_ready()
    wait(lambda: seen["ready"] == 3, "ready() sent no SleepReady")
    preparing[0] = False
    logind.PrepareForSleep(False)
    wait(lambda: said("sleeping 0") == wakes + 1, "logind's resume dropped while System1 relays")
    bus.release_name(SYSTEM1)
    bus.request_name(SYSTEM1)
    wait(lambda: len(holds) == 3, "System1 did not come back after its restart")
    login.PrepareForSleep(False)
    settle(LATE_S)
    if said("sleeping 0") != wakes + 1:
        fail("one sleep ended twice")

    # The end is missed altogether (both signals gone): System1 coming back makes the watch read PreparingForSleep.
    preparing[0] = True
    login.PrepareForSleep(True)
    wait(lambda: said("sleeping 1") == sleeps + 4, "System1's PrepareForSleep not followed")
    tell_ready()
    wait(lambda: seen["ready"] == 4, "ready() sent no SleepReady")
    reads = seen["preparing"]
    bus.release_name(SYSTEM1)
    wait(lambda: seen["preparing"] > reads, "System1 left during a sleep and PreparingForSleep was not read")
    settle(LATE_S)
    if said("sleeping 0") != wakes + 1:
        fail("a sleep ended while logind still prepares for it")
    preparing[0] = False
    bus.request_name(SYSTEM1)
    wait(lambda: said("sleeping 0") == wakes + 2, "a missed resume was not recovered from PreparingForSleep")
    wait(lambda: len(holds) == 4, "System1 did not come back after the missed resume")

    # The outputs power off late: SleepReady waits for them, and only for DARKEN_LIMIT_S.
    tell("lit")
    login.PrepareForSleep(True)
    wait(lambda: said("sleeping 1") == sleeps + 5, "System1's PrepareForSleep not followed")
    darkens = said("darken")
    tell_ready()
    wait(lambda: said("darken") == darkens + 1, "ready() did not power the outputs off")
    settled = said("settled")
    settle(DARKEN_LIMIT_S / 4)
    if seen["ready"] != 4 or said("settled") != settled:
        fail("the sleep went ahead while an output is still powered")
    tell("off")
    wait(lambda: seen["ready"] == 5, "no SleepReady once the outputs were off", DARKEN_LIMIT_S / 2)
    if [line for line in lines if line in ("told", "settled")][-2:] != ["told", "settled"]:
        fail("settled() ran inside outputSettled(), which can be an event of an output it destroys")
    login.PrepareForSleep(False)
    wait(lambda: said("sleeping 0") == wakes + 3, "System1's resume not followed")
    tell("lit")
    login.PrepareForSleep(True)
    wait(lambda: said("sleeping 1") == sleeps + 6, "System1's PrepareForSleep not followed")
    tell_ready()
    wait(lambda: seen["ready"] == 6, "an output that stays powered blocks the sleep", DARKEN_LIMIT_S * 2)
    login.PrepareForSleep(False)
    wait(lambda: said("sleeping 0") == wakes + 4, "System1's resume not followed")

    # A resume while the outputs still power off ends that sleep: their late power-off sends no SleepReady.
    login.PrepareForSleep(True)
    wait(lambda: said("sleeping 1") == sleeps + 7, "System1's PrepareForSleep not followed")
    tell_ready()
    wait(lambda: said("darken") == darkens + 3, "ready() did not power the outputs off")
    login.PrepareForSleep(False)
    wait(lambda: said("sleeping 0") == wakes + 5, "a resume during the power-off was dropped")
    tell("off")
    settle(DARKEN_LIMIT_S * 1.5)
    if seen["ready"] != 6:
        fail("SleepReady after the sleep already ended")

    # System1 takes the hold in a sleep it announced before: the watch joins that sleep, and its signal, should it still
    # come, does not start it twice.
    inhibits = seen["inhibit"]
    bus.release_name(SYSTEM1)
    wait(lambda: seen["inhibit"] > inhibits, "no own lock after System1 left")
    preparing[0] = True
    bus.request_name(SYSTEM1)
    wait(lambda: said("sleeping 1") == sleeps + 8, "a sleep that was already on its way was not joined")
    login.PrepareForSleep(True)
    settle(LATE_S / 4)
    if said("sleeping 1") != sleeps + 8:
        fail("one sleep started twice")
    tell_ready()
    wait(lambda: seen["ready"] == 7, "no SleepReady for a joined sleep")
    preparing[0] = False
    logind.PrepareForSleep(False)
    wait(lambda: said("sleeping 0") == wakes + 6, "logind's resume dropped after a joined sleep")
finally:
    child.stdin.close()
    child.wait(timeout=5)
print("PASS")
