#!/usr/bin/env python3
"""Stand-in for the compositor of a greeter (argv[1] = greeter) or of a user session (session), for several_people.sh.

It takes its logind session as a compositor does, so logind handles the VT switches, and speaks greetd's hand-off. It
obeys lines written to /run/su-test/<user>.cmd:
  login <user> <password>   greeter: logs in through greetd
  start <user> <password>   greeter: the same, for a session that never asks for the screen
  logout                    session: asks for the logout hand-off, ends once the screen is gone (or after 10 s)
  exit                      ends at once
  switch [user]             asks System1 to switch user, as the shell and the login screen do
  unlock                    session: the password was right
A session locks 0.2 s after System1's Leaving or logind's Lock, and says so in its LockedHint.
"""
import json, os, pwd, signal, socket, struct, subprocess, sys, threading, time
import dbus
import dbus.mainloop.glib
from gi.repository import GLib

dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)

role, user = sys.argv[1], pwd.getpwuid(os.getuid()).pw_name
mode = open("/run/su-test/mode-" + role).read().strip() if os.path.exists("/run/su-test/mode-" + role) else ""
log = open(f"/run/su-test/{user}.log", "a", buffering=1)
sys.stderr = log
say = lambda *a: print(f"{time.monotonic():.2f} {user}[{os.getpid()}]", *a, file=log)
vt = os.environ.get("XDG_VTNR", "?")
front = lambda: open("/sys/class/tty/tty0/active").read().strip() == "tty" + vt


def handoff(line):
    try:
        s = socket.socket(socket.AF_UNIX)
        s.connect(f"/run/greetd-handoff/{os.getuid()}.sock")
        s.sendall(line.encode() + b"\n")
        s.close()
        return True
    except OSError:
        return False


def stop(*_):
    say("SIGTERM")
    os._exit(0)


signal.signal(signal.SIGTERM, stop)
say("start", role, "vt", vt, "in front" if front() else "behind", os.environ.get("GREETD_HANDOFF_SESSION", ""))
if mode == "dies":
    sys.exit(1)
if mode == "early":  # before it takes its logind session
    time.sleep(2)
    sys.exit(1)
bus = dbus.SystemBus()
manager = dbus.Interface(bus.get_object("org.freedesktop.login1", "/org/freedesktop/login1"), "org.freedesktop.login1.Manager")
session = bus.get_object("org.freedesktop.login1", manager.GetSession(os.environ["XDG_SESSION_ID"]))
dbus.Interface(session, "org.freedesktop.login1.Session").TakeControl(False)
if mode == "silent":
    signal.signal(signal.SIGTERM, signal.SIG_IGN)
    time.sleep(600)
time.sleep(0.3)
handoff("switch")
for _ in range(1500):
    if front():
        break
    time.sleep(0.02)
time.sleep(0.2)
handoff("ready")
say("on screen")


class Greetd:
    def __init__(self):
        self.s = socket.socket(socket.AF_UNIX)
        self.s.connect(os.environ["GREETD_SOCK"])

    def ask(self, **message):
        data = json.dumps(message).encode()
        self.s.sendall(struct.pack("=I", len(data)) + data)
        (n,) = struct.unpack("=I", self.s.recv(4, socket.MSG_WAITALL))
        return json.loads(self.s.recv(n, socket.MSG_WAITALL))


def login(name, password, asks):
    g = Greetd()
    reply = g.ask(type="create_session", username=name)
    while reply["type"] == "auth_message":
        reply = g.ask(type="post_auth_message_response", response=password if reply["auth_message_type"] == "secret" else None)
    if reply["type"] == "success":
        env = ["XDG_SESSION_TYPE=wayland"] + (["GREETD_HANDOFF_SESSION=1"] if asks else [])
        reply = g.ask(type="start_session", cmd=[sys.executable, os.path.abspath(sys.argv[0]), "session"], env=env)
    say("login", name, reply.get("description", reply["type"]))


locked_now = False


def hint(locked):
    global locked_now
    if locked == locked_now:
        return False
    locked_now = locked
    dbus.Interface(session, "org.freedesktop.login1.Session").SetLockedHint(locked)
    say("locked" if locked else "unlocked")
    return False


def leaving(uid=os.getuid()):
    if uid == os.getuid() and mode != "nolock" and not locked_now:
        GLib.timeout_add(200, hint, True)


if role == "session":
    bus.add_signal_receiver(leaving, "Leaving", "org.andromeda.System1.People")
    bus.add_signal_receiver(leaving, "Lock", "org.freedesktop.login1.Session", path=session.object_path)
threading.Thread(target=GLib.MainLoop().run, daemon=True).start()
commands = f"/run/su-test/{user}.cmd"
while True:
    if os.path.exists(commands):
        words = open(commands).read().split()
        os.remove(commands)
        say("command", *words[:2])
        if words[0] in ("login", "start"):
            login(words[1], words[2], words[0] == "login")
        elif words[0] == "half":  # a login that stops at the password
            half = Greetd()
            half.ask(type="create_session", username=words[1])
        elif words[0] == "switch":
            asked = subprocess.run(
                ["busctl", "call", "org.andromeda.System1", "/org/andromeda/System1/People", "org.andromeda.System1.People",
                 "Switch", "s", " ".join(words[1:])], capture_output=True, text=True)
            say("switched" if asked.returncode == 0 else "not switched:", (asked.stdout + asked.stderr).strip())
        elif words[0] == "unlock":
            hint(False)
        elif words[0] == "exit":
            sys.exit(0)
        elif words[0] == "logout":
            say("logout asked", handoff("logout"))
            end = time.monotonic() + 10
            while front() and time.monotonic() < end:
                time.sleep(0.05)
            say("ends", "in front" if front() else "behind")
            sys.exit(0)
    time.sleep(0.05)
