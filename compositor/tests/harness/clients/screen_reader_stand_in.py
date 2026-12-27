#!/usr/bin/python3
# Stands in for `orca` in checks/input/screen_reader.sh. It calls org.freedesktop.a11y.KeyboardMonitor on the session
# bus as the lines of the FIFO $SCREEN_READER_CONTROL say (watch, grab-all, grabs MODIFIER KEYSYM STATE) and logs to
# $SCREEN_READER_LOG its start, each command's answer and each KeyEvent.
import os
import sys

import dbus
import dbus.mainloop.glib
from gi.repository import GLib

INTERFACE = "org.freedesktop.a11y.KeyboardMonitor"
PATH = "/org/freedesktop/a11y/Manager"

log = open(os.environ["SCREEN_READER_LOG"], "a", buffering=1)
control = open(os.environ["SCREEN_READER_CONTROL"], "r+b", buffering=0)


def say(line):
    log.write(line + "\n")


def key_event(released, _state, keysym, _unichar, keycode):
    say(f"key released={int(released)} keysym={int(keysym):#x} keycode={int(keycode)}")


def command(_source, _condition):
    name, *args = control.readline().decode().split()
    try:
        if name == "watch":
            monitor.WatchKeyboard()
        elif name == "grab-all":
            monitor.GrabKeyboard()
        elif name == "grabs":
            modifier, keysym, state = (dbus.UInt32(int(arg, 0)) for arg in args)
            monitor.SetKeyGrabs(dbus.Array([modifier], signature="u"), dbus.Array([(keysym, state)], signature="(uu)"))
        say(f"done {name}")
    except dbus.DBusException as error:
        say(f"refused {name} {error.get_dbus_name()}")
    return True


dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
bus = dbus.SessionBus()
monitor = dbus.Interface(bus.get_object("org.freedesktop.a11y.Manager", PATH, introspect=False), INTERFACE)
bus.add_signal_receiver(key_event, "KeyEvent", INTERFACE, path=PATH)
GLib.io_add_watch(control, GLib.PRIORITY_DEFAULT, GLib.IO_IN, command)
say(f"started pid={os.getpid()} args={' '.join(sys.argv[1:])}")
GLib.MainLoop().run()
