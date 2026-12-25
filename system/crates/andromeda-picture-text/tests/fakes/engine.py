#!/usr/bin/env python3
"""Stands in for the sandboxed child (`engine child <shipped> <downloads>`), speaking its frames.

A picture of height h has h // 10 lines of one word each. Its first pixel byte says how it goes: 0 reads, 1 ends the
process at the first line, 2 never answers it, 3 reads as Cyrillic read with Latin letters, 4 holds each line until the
file "gate" is there. What is asked for goes to the file "log".
"""

import os
import struct
import sys
import time

CRASH, HANG, CYRILLIC, GATED = 1, 2, 3, 4
WORDS = "alpha bravo delta echo golf hotel india kilo lima mike oscar papa romeo sierra tango victor".split()


def note(*what):
    with open(os.path.join(os.environ["FAKE_DIR"], "log"), "a") as out:
        print(*what, file=out)


def send(body):
    sys.stdout.buffer.write(struct.pack("<I", len(body)) + body)
    sys.stdout.buffer.flush()


def receive():
    head = sys.stdin.buffer.read(4)
    if len(head) < 4:
        return None
    return sys.stdin.buffer.read(struct.unpack("<I", head)[0])


def quad(width, line):
    return struct.pack("<8f", 0, 10 * line, width, 10 * line, width, 10 * line + 8, 0, 10 * line + 8)


def reading(job, line, reader, width, text, confidence):
    words = struct.pack("<II", 0, len(text.encode())) + quad(width, line)
    head = struct.pack("<BIIBffI", 3, job, line, reader, confidence, 0.0, 1)
    send(head + words + text.encode())


def read(picture, job, line, reader):
    how, width = picture["pixels"][0], picture["width"]
    if how == CRASH:
        sys.exit(1)
    if how == HANG:
        time.sleep(3600)
    while how == GATED and not os.path.exists(os.path.join(os.environ["FAKE_DIR"], "gate")):
        time.sleep(0.005)
    if how != CYRILLIC:
        reading(job, line, reader, width, WORDS[line % len(WORDS)], 0.99)
    elif reader == 4:
        reading(job, line, reader, width, "Закрыть окно", 0.99)
    else:
        reading(job, line, reader, width, "3akpbITb OKHO", 0.9)


def main():
    send(b"\x01")
    pictures = {}
    while (body := receive()) is not None:
        tag, job = body[0], struct.unpack("<I", body[1:5])[0]
        if tag == 1:
            width, height = struct.unpack("<II", body[5:13])
            pictures[job] = {"width": width, "height": height, "pixels": b""}
        elif tag == 2 and job in pictures:
            pictures[job]["pixels"] += body[5:]
        elif tag == 3 and job in pictures:
            picture = pictures[job]
            width, height, pixels = picture["width"], picture["height"], picture["pixels"]
            note("picture", job, width, height, len(pixels), pixels[0], pixels[-1])
            lines = height // 10
            found = b"".join(struct.pack("<I", 0) + quad(width, line) for line in range(lines))
            send(struct.pack("<BII", 2, job, lines) + found)
        elif tag == 4:
            line, reader = struct.unpack("<IB", body[5:10])
            note("read", job, line, reader)
            if job in pictures:
                read(pictures[job], job, line, reader)
        elif tag == 5:
            note("close", job)
            pictures.pop(job, None)


main()
