#!/usr/bin/env python3
"""Writes a small ICC display profile. Usage: icc_profile.py FILE NAME [--blue-max N] [--version-4]

Display P3 primaries with gamma 2.2; --blue-max adds a calibration (vcgt) that ends the blue curve at N (0 to 1).
NAME goes into the version 2 profile byte for byte, so it can hold what is not ASCII, as real ones do. --version-4
stores it as UTF-16, the way version 4 does.
"""
import os
import struct
import sys

PRIMARIES = ((0.680, 0.320), (0.265, 0.690), (0.150, 0.060))
WHITE = (0.3127, 0.3290)
D50 = (0.9642, 1.0, 0.8249)
BRADFORD = ((0.8951, 0.2664, -0.1614), (-0.7502, 1.7135, 0.0367), (0.0389, -0.0685, 1.0296))


def multiply(a, b):
    return [[sum(a[i][k] * b[k][j] for k in range(3)) for j in range(len(b[0]))] for i in range(3)]


def invert(m):
    (a, b, c), (d, e, f), (g, h, i) = m
    det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g)
    return [
        [(e * i - f * h) / det, (c * h - b * i) / det, (b * f - c * e) / det],
        [(f * g - d * i) / det, (a * i - c * g) / det, (c * d - a * f) / det],
        [(d * h - e * g) / det, (b * g - a * h) / det, (a * e - b * d) / det],
    ]


def xyz(x, y):
    return (x / y, 1.0, (1 - x - y) / y)


def colorants():
    """The columns are the primaries' XYZ, adapted from the display's white to D50 as ICC wants them."""
    corners = [list(row) for row in zip(*(xyz(*p) for p in PRIMARIES))]
    white = xyz(*WHITE)
    scale = multiply(invert(corners), [[v] for v in white])
    matrix = [[corners[i][j] * scale[j][0] for j in range(3)] for i in range(3)]
    source, target = (multiply(BRADFORD, [[v] for v in w]) for w in (white, D50))
    ratio = [[target[i][0] / source[i][0] if i == j else 0.0 for j in range(3)] for i in range(3)]
    adapted = multiply(multiply(multiply(invert(BRADFORD), ratio), BRADFORD), matrix)
    return [[adapted[i][j] for i in range(3)] for j in range(3)]


def fixed(*values):
    return b"".join(struct.pack(">i", round(v * 65536)) for v in values)


def main():
    path, name, options = sys.argv[1], os.fsencode(sys.argv[2]), sys.argv[3:]
    blue_max = float(options[options.index("--blue-max") + 1]) if "--blue-max" in options else None
    description = b"desc" + bytes(4) + struct.pack(">I", len(name) + 1) + name + b"\0" + bytes(4 + 4 + 2 + 1 + 67)
    version = 0x02400000
    if "--version-4" in options:
        text = name.decode().encode("utf-16-be")
        description = b"mluc" + bytes(4) + struct.pack(">II2s2sII", 1, 12, b"en", b"US", len(text), 28) + text
        version = 0x04400000
    gamma = b"curv" + bytes(4) + struct.pack(">IH", 1, round(2.2 * 256))
    tags = {
        b"desc": description,
        b"cprt": b"text" + bytes(4) + b"No copyright\0",
        b"wtpt": b"XYZ " + bytes(4) + fixed(*D50),
        b"rTRC": gamma,
        b"gTRC": gamma,
        b"bTRC": gamma,
    }
    for tag, color in zip((b"rXYZ", b"gXYZ", b"bXYZ"), colorants()):
        tags[tag] = b"XYZ " + bytes(4) + fixed(*color)
    if blue_max is not None:
        # The formula form: gamma, least and greatest value of each channel.
        tags[b"vcgt"] = b"vcgt" + bytes(4) + struct.pack(">I", 1) + fixed(1, 0, 1, 1, 0, 1, 1, 0, blue_max)

    table, data = b"", b""
    start = 128 + 4 + 12 * len(tags)
    for tag, value in tags.items():
        table += struct.pack(">4sII", tag, start + len(data), len(value))
        data += value + bytes(-len(value) % 4)
    header = struct.pack(
        ">I4sI4s4s4s6H4s4sI4s4s8sI", start + len(data), b"", version, b"mntr", b"RGB ", b"XYZ ",
        2026, 1, 1, 0, 0, 0, b"acsp", b"", 0, b"", b"", b"", 0,
    ) + fixed(*D50)
    with open(path, "wb") as file:
        file.write(header.ljust(128, b"\0") + struct.pack(">I", len(tags)) + table + data)


main()
