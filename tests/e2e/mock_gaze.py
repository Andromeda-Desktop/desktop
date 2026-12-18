#!/usr/bin/env python3
"""Mock com.gundulabs.Gaze (and login1's PrepareForSleep) on DBUS_SYSTEM_BUS_ADDRESS.

Every Gaze call is appended to argv[1]. The test drives it through dsk.test.Gaze: SetEnrolled(b), SetClaimFails(b),
Finish(result, rgb, ir, judged) ends the running verify with VerifyStatus, Status(s) sends FaceStatus, Sleep(b) sends
PrepareForSleep, and Quit() exits as if gazed died. Answers PamInternal like gazed. ListFaces, DeleteFace and
RenameFace work on two stored faces.
"""
import os
import sys
import time

import dbus
import dbus.mainloop.glib
import dbus.service
from gi.repository import GLib

GAZE = "com.gundulabs.Gaze"
TEST = "dsk.test.Gaze"
LOGIN = "org.freedesktop.login1.Manager"
PROPS = "org.freedesktop.DBus.Properties"


def record(line):
    with open(sys.argv[1], "a") as out:
        out.write(line + "\n")


class Gaze(dbus.service.Object):
    def __init__(self, bus):
        super().__init__(bus, "/com/gundulabs/Gaze")
        self.enrolled = True
        self.faces = ["Face", "With glasses"]
        self.claim_fails = False
        self.claimant = None
        self.pam_internal = []

    @dbus.service.method(GAZE, in_signature="s", out_signature="b")
    def HasEnrolledFaces(self, username):
        record(f"HasEnrolledFaces {username}")
        return self.enrolled

    @dbus.service.method(GAZE, out_signature="b")
    def IsCameraAvailable(self):
        return True

    @dbus.service.method(GAZE, in_signature="s", out_signature="a(subb)")
    def ListFaces(self, username):
        record(f"ListFaces {username}")
        return dbus.Array([(f, dbus.UInt32(5), True, True) for f in self.faces], signature="(subb)")

    @dbus.service.method(GAZE, in_signature="ss", out_signature="b")
    def DeleteFace(self, username, face):
        record(f"DeleteFace {username} {face}")
        if face not in self.faces:
            return False
        self.faces.remove(face)
        return True

    @dbus.service.method(GAZE, in_signature="sss", out_signature="b")
    def RenameFace(self, username, old, new):
        record(f"RenameFace {username} {old} {new}")
        if old not in self.faces or new in self.faces:
            return False
        self.faces[self.faces.index(old)] = new
        return True

    @dbus.service.method(GAZE, in_signature="s", sender_keyword="sender")
    def Claim(self, username, sender):
        record(f"Claim {username}")
        if self.claim_fails or self.claimant not in (None, sender):
            raise dbus.exceptions.DBusException("the camera is in use", name="org.freedesktop.DBus.Error.Failed")
        self.claimant = sender

    @dbus.service.method(GAZE, sender_keyword="sender")
    def Release(self, sender):
        record("Release")
        if self.claimant == sender:
            self.claimant = None

    @dbus.service.method(GAZE, in_signature="ss")
    def VerifyStartFor(self, face, service):
        record(f"VerifyStartFor {service}")

    @dbus.service.method(GAZE)
    def VerifyStop(self):
        record("VerifyStop")

    @dbus.service.method(GAZE, in_signature="s")
    def AddPamInternal(self, service):
        record(f"AddPamInternal {service}")
        if service not in self.pam_internal:
            self.pam_internal.append(service)

    @dbus.service.method(PROPS, in_signature="ss", out_signature="v")
    def Get(self, interface, prop):
        if prop == "PamInternal":
            return dbus.Array(self.pam_internal, signature="s")
        raise dbus.exceptions.DBusException(prop, name="org.freedesktop.DBus.Error.UnknownProperty")

    @dbus.service.signal(GAZE, signature="s")
    def FaceStatus(self, status):
        pass

    @dbus.service.signal(GAZE, signature="sa(sddbddb)ss")
    def VerifyStatus(self, result, faces, rgb, ir):
        pass

    @dbus.service.method(TEST, in_signature="b")
    def SetEnrolled(self, enrolled):
        self.enrolled = bool(enrolled)

    @dbus.service.method(TEST, in_signature="b")
    def SetClaimFails(self, fails):
        self.claim_fails = bool(fails)

    @dbus.service.method(TEST, in_signature="s")
    def Status(self, status):
        self.FaceStatus(status)

    @dbus.service.method(TEST, in_signature="sssb")
    def Finish(self, result, rgb, ir, judged):
        faces = [("default", 0.62, 0.0, True, 0.9, 0.0, False)] if judged else []
        self.VerifyStatus(result, dbus.Array(faces, signature="(sddbddb)"), rgb, ir)

    @dbus.service.method(TEST)
    def Quit(self):
        GLib.idle_add(loop.quit)


class Login(dbus.service.Object):
    def __init__(self, bus):
        super().__init__(bus, "/org/freedesktop/login1")
        self.pipes = []
        self.sleep_delay_fd = None
        self.observed_sleep = None

    @dbus.service.signal(LOGIN, signature="b")
    def PrepareForSleep(self, sleeping):
        pass

    @dbus.service.method(TEST, in_signature="b")
    def Sleep(self, sleeping):
        self.PrepareForSleep(sleeping)

    @dbus.service.method(TEST, out_signature="b")
    def HasSleepDelay(self):
        """Confirm the compositor still holds the current private login1 sleep inhibitor."""
        if self.sleep_delay_fd is None:
            return False
        try:
            os.read(self.sleep_delay_fd, 1)
        except BlockingIOError:
            return True
        return False

    @dbus.service.method(TEST, out_signature="b")
    def StartObservedSleep(self):
        """Start the ordinary sleep signal and time the release of its existing inhibitor."""
        if self.observed_sleep is not None or not self.HasSleepDelay():
            return False
        self.observed_sleep = (self.sleep_delay_fd, time.monotonic_ns())
        self.PrepareForSleep(True)
        return True

    def sleep_delay_closed(self, fd, condition):
        if self.sleep_delay_fd == fd:
            self.sleep_delay_fd = None
        if self.observed_sleep is not None and self.observed_sleep[0] == fd:
            _, started = self.observed_sleep
            self.observed_sleep = None
            if condition & GLib.IO_HUP:
                elapsed_us = (time.monotonic_ns() - started) // 1000
                print(f"observed sleep inhibitor released: {elapsed_us} us", flush=True)
        os.close(fd)
        return False  # Remove this watch; a later hold uses its own pipe.

    @dbus.service.method(LOGIN, in_signature="ssss", out_signature="h")
    def Inhibit(self, what, who, why, mode):
        read_end, write_end = os.pipe()
        if what == "sleep" and who == "andromeda" and mode == "delay":
            os.set_blocking(read_end, False)
            self.sleep_delay_fd = read_end
            GLib.io_add_watch(
                read_end, GLib.PRIORITY_DEFAULT, GLib.IO_HUP | GLib.IO_ERR | GLib.IO_NVAL,
                self.sleep_delay_closed,
            )
        else:
            self.pipes.append(read_end)
        fd = dbus.types.UnixFd(write_end)
        os.close(write_end)
        return fd

    @dbus.service.method(LOGIN, in_signature="u", out_signature="o")
    def GetSessionByPID(self, pid):
        return "/org/freedesktop/login1/session/test"


dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
bus = dbus.bus.BusConnection(os.environ["DBUS_SYSTEM_BUS_ADDRESS"])
names = [dbus.service.BusName(GAZE, bus), dbus.service.BusName("org.freedesktop.login1", bus)]
gaze = Gaze(bus)
login = Login(bus)


# As gazed does (gaze/src/main.rs watch_claim_owner): a claimant that leaves the bus loses its claim.
def owner_changed(name, old, new):
    if not new and name == gaze.claimant:
        record("ClaimantLeft")
        gaze.claimant = None


bus.add_signal_receiver(owner_changed, signal_name="NameOwnerChanged", dbus_interface="org.freedesktop.DBus")
loop = GLib.MainLoop()
print("ready", flush=True)
loop.run()
