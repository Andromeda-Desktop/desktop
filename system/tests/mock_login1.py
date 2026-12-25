#!/usr/bin/env python3
# logind on a test system bus: session "c1" of the caller's uid (no session by PID, so GetUser's Display finds it),
# session "c2" of uid 4242, both active on seat0 with "c1" at its screen, and the inhibitors that argv[2] holds at each call, one "what mode uid" per line. Power,
# firmware-setup, brightness and scheduled-shutdown calls only append a line to argv[1]; nothing reboots or suspends.
# A suspend call emits PrepareForSleep(true); scheduling or cancelling emits the ScheduledShutdown change.
# test.Login1.Sleep(b) emits PrepareForSleep(b). When andromeda-system closes its delay inhibitor fd, argv[1].sleep
# gets "released <ms since the last PrepareForSleep(true)>". argv[1].lid gets "held" and "free" for the shell's
# handle-lid-switch inhibitor.
import os
import sys
import time

import dbus
import dbus.mainloop.glib
import dbus.service
from gi.repository import GLib

ROOT = "/org/freedesktop/login1"
MANAGER = "org.freedesktop.login1.Manager"
SESSION = "org.freedesktop.login1.Session"
PROPS = "org.freedesktop.DBus.Properties"
UID = os.getuid()
SESSIONS = {"c1": UID, "c2": 4242}
LOG = sys.argv[1]
INHIBITORS = sys.argv[2]
FIRMWARE_CASE = os.environ.get("MOCK_LOGIN1_FIRMWARE_CASE")
KEEP = []
SCHEDULED = ["", dbus.UInt64(2**64 - 1)]
SLEEP_AT = [0.0]


def firmware_fixture(key, default):
    if FIRMWARE_CASE:
        try:
            with open(FIRMWARE_CASE + "." + key) as item:
                return item.read().strip()
        except FileNotFoundError:
            pass
    return default


def record(line):
    with open(LOG, "a") as log:
        log.write(line + "\n")


def released(fd, _condition):
    with open(LOG + ".sleep", "a") as log:
        log.write(f"released {int((time.monotonic() - SLEEP_AT[0]) * 1000)}\n")
    os.close(fd)
    return False


def lid(fd, _condition=None):
    with open(LOG + ".lid", "a") as log:
        log.write("held\n" if fd is None else "free\n")
    if fd is not None:
        os.close(fd)
    return False


class Login1(dbus.service.FallbackObject):
    def __init__(self, bus):
        super().__init__(bus, ROOT)
        self.fixture_bus = bus

    @dbus.service.method(MANAGER, out_signature="a(susso)")
    def ListSessions(self):
        return [(sid, dbus.UInt32(uid), f"user{uid}", "seat0", dbus.ObjectPath(f"{ROOT}/session/{sid}"))
                for sid, uid in SESSIONS.items()]

    @dbus.service.method(MANAGER, out_signature="a(ssssuu)")
    def ListInhibitors(self):
        with open(INHIBITORS) as rows:
            return [(what, "app", "why", mode, dbus.UInt32(int(uid)), dbus.UInt32(1))
                    for what, mode, uid in (row.split() for row in rows if row.strip())]

    @dbus.service.method(MANAGER, in_signature="u", out_signature="o")
    def GetSessionByPID(self, pid):
        raise dbus.exceptions.DBusException("no session", name="org.freedesktop.login1.NoSessionForPID")

    @dbus.service.method(MANAGER, in_signature="s", out_signature="o")
    def GetSession(self, sid):
        return dbus.ObjectPath(f"{ROOT}/session/{sid}")

    @dbus.service.method(MANAGER, in_signature="u", out_signature="o")
    def GetUser(self, uid):
        return dbus.ObjectPath(f"{ROOT}/user/_{uid}")

    @dbus.service.method(MANAGER, out_signature="s")
    def CanReboot(self):
        return "yes"

    @dbus.service.method(MANAGER, out_signature="s")
    def CanSuspend(self):
        return "yes"

    @dbus.service.method(MANAGER, out_signature="s")
    def CanRebootToFirmwareSetup(self):
        return firmware_fixture("capability", "yes") if FIRMWARE_CASE else "na"

    @dbus.service.method(MANAGER, in_signature="t")
    def RebootWithFlags(self, flags):
        record(f"RebootWithFlags {flags}")
        mode = firmware_fixture("reply", "accept")
        if FIRMWARE_CASE:
            with open(FIRMWARE_CASE + ".attempted", "w") as item:
                item.write("yes")
        ambiguous = {"unknown": "NoReply", "generic": "Failed", "timed-out": "TimedOut"}
        if mode in ambiguous:
            raise dbus.exceptions.DBusException("unknown fixture outcome", name="org.freedesktop.DBus.Error." + ambiguous[mode])
        if mode in ("reject", "restore-failed", "shutdown", "scheduled", "scheduled-unknown", "owner-at-rollback"):
            raise dbus.exceptions.DBusException("fixture refused reboot", name="org.freedesktop.DBus.Error.AccessDenied")

    @dbus.service.method(MANAGER, in_signature="t")
    def SuspendWithFlags(self, flags):
        record(f"SuspendWithFlags {flags}")
        self.Sleep(True)

    @dbus.service.method("test.Login1", in_signature="b")
    def Sleep(self, start):
        if start:
            SLEEP_AT[0] = time.monotonic()
        self.PrepareForSleep(start)

    @dbus.service.signal(MANAGER, signature="b")
    def PrepareForSleep(self, start):
        pass

    @dbus.service.signal(PROPS, signature="sa{sv}as")
    def PropertiesChanged(self, interface, changed, invalidated):
        pass

    @dbus.service.method(MANAGER, in_signature="st")
    def ScheduleShutdown(self, action, usec):
        record(f"ScheduleShutdown {action} {usec}")
        SCHEDULED[:] = [str(action), dbus.UInt64(usec)]
        self.PropertiesChanged(MANAGER, {"ScheduledShutdown": dbus.Struct(SCHEDULED)}, [])

    @dbus.service.method(MANAGER, out_signature="b")
    def CancelScheduledShutdown(self):
        record("CancelScheduledShutdown")
        SCHEDULED[:] = ["", dbus.UInt64(2**64 - 1)]
        self.PropertiesChanged(MANAGER, {"ScheduledShutdown": dbus.Struct(SCHEDULED)}, [])
        return True

    @dbus.service.method(MANAGER, in_signature="b")
    def SetRebootToFirmwareSetup(self, enable):
        record(f"SetRebootToFirmwareSetup {bool(enable)}")
        if FIRMWARE_CASE:
            if not enable and firmware_fixture("reply", "accept") == "restore-failed":
                raise dbus.exceptions.DBusException("fixture refused restoration", name="org.freedesktop.DBus.Error.AccessDenied")
            with open(FIRMWARE_CASE + ".flag", "w") as flag:
                flag.write("true" if enable else "false")

    @dbus.service.method(MANAGER, in_signature="ssss", out_signature="h")
    def Inhibit(self, what, who, why, mode):
        read, write = os.pipe()
        KEEP.append(write)
        record(f"Inhibit {what} {mode} {who}")
        if who == "andromeda-system":
            GLib.io_add_watch(write, GLib.PRIORITY_DEFAULT, GLib.IO_ERR, released)
        elif what == "handle-lid-switch":
            lid(None)
            GLib.io_add_watch(write, GLib.PRIORITY_DEFAULT, GLib.IO_ERR, lid)
        fd = dbus.types.UnixFd(read)
        os.close(read)
        return fd

    @dbus.service.method(SESSION, in_signature="ssu", rel_path_keyword="path")
    def SetBrightness(self, subsystem, name, value, path=None):
        record(f"SetBrightness {path} {subsystem} {name} {value}")

    @dbus.service.method(PROPS, in_signature="s", out_signature="a{sv}", rel_path_keyword="path")
    def GetAll(self, interface, path=None):
        values = {"ScheduledShutdown": dbus.Struct(SCHEDULED, signature="st"), "HandleLidSwitch": "suspend",
                  "BlockInhibited": "idle", "PreparingForSleep": False, "NAutoVTs": dbus.UInt32(6),
                  "InhibitDelayMaxUSec": dbus.UInt64(1_500_000)}
        if FIRMWARE_CASE:
            attempted = firmware_fixture("attempted", "no") == "yes"
            mode = firmware_fixture("reply", "accept")
            values["PreparingForShutdown"] = dbus.Boolean(attempted and mode == "shutdown")
            if attempted and mode == "scheduled":
                values["ScheduledShutdown"] = dbus.Struct(("reboot", dbus.UInt64(10000000)), signature="st")
            if attempted and mode == "scheduled-unknown":
                del values["ScheduledShutdown"]
            if attempted and mode == "owner-at-rollback":
                self.fixture_bus.release_name("org.freedesktop.login1")
        return values

    @dbus.service.method(PROPS, in_signature="ss", out_signature="v", rel_path_keyword="path")
    def Get(self, interface, name, path=None):
        if interface == MANAGER:
            if FIRMWARE_CASE and name == "RebootToFirmwareSetup":
                read_mode = firmware_fixture("read", "available")
                if read_mode == "owner-before-arm":
                    self.fixture_bus.release_name("org.freedesktop.login1")
                elif read_mode != "available":
                    raise dbus.exceptions.DBusException("fixture cannot read flag", name="org.freedesktop.DBus.Error.Failed")
                return dbus.Boolean(firmware_fixture("flag", "false") == "true")
            return self.GetAll(interface)[name]
        if path.startswith("/seat/"):
            return dbus.Struct(("c1", dbus.ObjectPath(f"{ROOT}/session/c1")))  # ActiveSession
        if path.startswith("/user/"):
            return dbus.Struct(("c1", dbus.ObjectPath(f"{ROOT}/session/c1")))
        sid = path.rsplit("/", 1)[-1]
        if name == "User":
            uid = SESSIONS[sid]
            return dbus.Struct((dbus.UInt32(uid), dbus.ObjectPath(f"{ROOT}/user/_{uid}")))
        if name in ("Active", "LockedHint"):
            return True
        return {"Type": "wayland", "State": "active"}.get(name, "user")


dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
bus = dbus.bus.BusConnection(os.environ["DBUS_SYSTEM_BUS_ADDRESS"])
name = dbus.service.BusName("org.freedesktop.login1", bus)
Login1(bus)
print("ready", flush=True)
GLib.MainLoop().run()
