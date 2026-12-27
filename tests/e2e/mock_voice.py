#!/usr/bin/env python3
"""Mock org.andromeda.Speech1 that reads: Sentence and Word for each one of the text, a word every argv[3] ms.

Calls are appended to argv[1]. argv[2]: the voices, as name:language:state,... ; one that is "absent" is downloaded at once.
"""
import re
import sys

import dbus
import dbus.mainloop.glib
import dbus.service
from gi.repository import GLib

NAME = "org.andromeda.Speech1"
SIZE = 64_000_000


def log(text):
    with open(sys.argv[1], "a") as f:
        f.write(text.replace("\n", "|") + "\n")


class Speech(dbus.service.Object):
    def __init__(self, bus):
        super().__init__(bus, "/org/andromeda/Speech1")
        self.id = 0
        self.voices = [voice.split(":") for voice in sys.argv[2].split(",")]
        self.step = int(sys.argv[3])
        self.words, self.at, self.timer, self.paused = [], 0, 0, False

    @dbus.service.method(NAME, out_signature="a(sssssstst)")
    def Models(self):
        return [(name, "voice", tag, name.title(), "CC BY 4.0", "Somebody", dbus.UInt64(SIZE), state, dbus.UInt64(0)) for name, tag, state in self.voices]

    @dbus.service.method(NAME, in_signature="ssd", out_signature="u")
    def Speak(self, text, voice, rate):
        if self.timer:
            GLib.source_remove(self.timer)
            self.Ended(self.id, "replaced")
        self.id += 1
        log(f"Speak {voice} {rate:g} {text}")
        self.words, self.at, self.paused = [], 0, False
        start = 0
        for number, sentence in enumerate(re.split(r"(?<=[.!?।])\s+|\n\n", text)):
            start = text.index(sentence, start)
            for word in re.finditer(r"\S+", sentence):
                span = [len(text[:at].encode()) for at in (start, start + len(sentence), start + word.start(), start + word.end())]
                self.words.append((number, span, sentence))
            start += len(sentence)
        self.timer = GLib.timeout_add(self.step, self.say)
        return self.id

    def say(self):
        if self.paused:
            return True
        if self.at >= len(self.words):
            self.timer = 0
            log("Done")
            self.Ended(self.id, "done")
            return False
        number, span, sentence = self.words[self.at]
        if self.at == 0 or self.words[self.at - 1][0] != number:
            log(f"Sentence {sentence}")
            self.Sentence(self.id, span[0], span[1])
        self.Word(self.id, span[2], span[3])
        self.at += 1
        return True

    @dbus.service.method(NAME, in_signature="u")
    def Pause(self, _id):
        log("Pause")
        self.paused = True

    @dbus.service.method(NAME, in_signature="u")
    def Resume(self, _id):
        log("Resume")
        self.paused = False

    @dbus.service.method(NAME, in_signature="ui")
    def Skip(self, _id, by):
        log(f"Skip {by}")
        now = self.words[max(0, self.at - 1)][0] + by
        self.at = next((i for i, word in enumerate(self.words) if word[0] >= now), len(self.words))

    @dbus.service.method(NAME, in_signature="ud")
    def SetRate(self, _id, rate):
        log(f"SetRate {rate:g}")

    @dbus.service.method(NAME, in_signature="u")
    def Stop(self, _id):
        log("Stop")
        if self.timer:
            GLib.source_remove(self.timer)
            self.timer = 0

    @dbus.service.method(NAME, in_signature="s")
    def Download(self, name):
        log(f"Download {name}")
        for part in (1, 2, 3):
            GLib.timeout_add(part * 400, lambda part=part: self.ModelChanged(name, "loading", dbus.UInt64(SIZE * part // 4), "") and False)
        GLib.timeout_add(1600, self.got, name)

    def got(self, name):
        for voice in self.voices:
            if voice[0] == name:
                voice[2] = "ready"
        self.ModelChanged(name, "ready", dbus.UInt64(SIZE), "")
        return False

    @dbus.service.signal(NAME, signature="uuu")
    def Sentence(self, _id, _start, _end):
        pass

    @dbus.service.signal(NAME, signature="uuu")
    def Word(self, _id, _start, _end):
        pass

    @dbus.service.signal(NAME, signature="us")
    def Ended(self, _id, _reason):
        pass

    @dbus.service.signal(NAME, signature="ssts")
    def ModelChanged(self, _name, _state, _loaded, _reason):
        pass


dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
session = dbus.SessionBus()
Speech(session)
owned = dbus.service.BusName(NAME, session)
print("ready", flush=True)
GLib.MainLoop().run()
