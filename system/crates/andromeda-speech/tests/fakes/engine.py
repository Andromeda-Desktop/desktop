#!/usr/bin/env python3
"""Stands in for the sandboxed child of a model (`engine child <kind> <folder>`, `engine child plain <language>`),
speaking its frames.

A voice makes 2000 samples for each word of a sentence, the first half of the words in the first chunk. A listening
model hears the next of three words in each piece of sound that is not silence. It loads while `loading` is there.
"""

import os
import re
import struct
import sys
import time

WORD = 2000
HEARD = [" one", " two", " three"]


def send(body):
    sys.stdout.buffer.write(struct.pack("<I", len(body)) + body)
    sys.stdout.buffer.flush()


def receive():
    head = sys.stdin.buffer.read(4)
    if len(head) < 4:
        return None
    return sys.stdin.buffer.read(struct.unpack("<I", head)[0])


def chunk(words, rate, last):
    length = int(WORD / rate)
    table = b"".join(struct.pack("<III", start, end, i * length) for i, (start, end) in enumerate(words))
    send(struct.pack("<BBI", 2, last, len(words)) + table + bytes(2 * length * len(words)))


def main():
    kind = sys.argv[2]
    with open(os.path.join(os.environ["FAKE_DIR"], "started"), "a") as out:
        print(kind if kind != "plain" else f"plain {sys.argv[3]}", file=out)
    while os.path.exists(os.path.join(os.environ["FAKE_DIR"], "loading")):
        time.sleep(0.01)
    send(struct.pack("<BI", 1, 16000 if kind == "listen" else 22050))
    rest = []
    said = {}
    while (body := receive()) is not None:
        tag = body[0]
        if tag == 1:
            rate = struct.unpack("<f", body[1:5])[0]
            text = body[5:].decode()
            words = []
            for found in re.finditer(r"[^\s.,!?]+", text):
                start = len(text[: found.start()].encode())
                words.append((start, start + len(found.group().encode())))
            half = max(1, len(words) // 2)
            rest = words[half:]
            chunk(words[:half], rate, not rest)
        elif tag == 2:
            chunk(rest, struct.unpack("<f", body[1:5])[0], True)
            rest = []
        elif tag == 3:
            stream = struct.unpack("<I", body[1:5])[0]
            loud = any(body[6:])
            text = ""
            if loud and said.get(stream, 0) < len(HEARD):
                text = HEARD[said.get(stream, 0)]
                said[stream] = said.get(stream, 0) + 1
            send(struct.pack("<Bf", 3, 0.5 if loud else 0.0) + text.encode())
        else:
            send(struct.pack("<B", 4))


main()
