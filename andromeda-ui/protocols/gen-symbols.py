#!/usr/bin/env python3
"""Usage: gen-symbols.py symbols.toml tabler.json OUT.h   the hand-drawn symbols as constant path tables, by codepoint
       gen-symbols.py --svg symbols.toml                  the same drawings as JSON {name: svg markup}, for mockups"""
import json
import math
import re
import sys
import tomllib

GRID = 16.0
OWN_PREFIX = "andromeda-"
OWN_CODEPOINT = 0xF0000  # Supplementary Private Use Area-A; Tabler stays below it
KINDS = {"fill": 0, "line": 1, "soft": 2}
TOKEN = re.compile(r"[A-Za-z]|[-+]?(?:\d+\.?\d*|\.\d+)(?:[eE][-+]?\d+)?")
ARITY = {"M": 2, "L": 2, "H": 1, "V": 1, "C": 6, "S": 4, "A": 7, "Z": 0}


def arc_to_cubics(x0, y0, rx, ry, rotation, large, sweep, x, y):
    if (x0, y0) == (x, y):
        return []
    if rx == 0 or ry == 0:
        return [(x0, y0, x, y, x, y)]
    rx, ry, phi = abs(rx), abs(ry), math.radians(rotation)
    cos, sin = math.cos(phi), math.sin(phi)
    dx, dy = (x0 - x) / 2, (y0 - y) / 2
    px, py = cos * dx + sin * dy, -sin * dx + cos * dy
    grow = math.sqrt(max(1.0, (px / rx) ** 2 + (py / ry) ** 2))
    rx, ry = rx * grow, ry * grow
    den = (rx * py) ** 2 + (ry * px) ** 2
    root = math.sqrt(max(0.0, ((rx * ry) ** 2 - den) / den)) * (-1 if large == sweep else 1)
    cxp, cyp = root * rx * py / ry, -root * ry * px / rx
    cx, cy = cos * cxp - sin * cyp + (x0 + x) / 2, sin * cxp + cos * cyp + (y0 + y) / 2
    start = math.atan2((py - cyp) / ry, (px - cxp) / rx)
    end = math.atan2((-py - cyp) / ry, (-px - cxp) / rx)
    sweep_angle = end - start
    if sweep and sweep_angle < 0:
        sweep_angle += 2 * math.pi
    elif not sweep and sweep_angle > 0:
        sweep_angle -= 2 * math.pi
    count = max(1, math.ceil(abs(sweep_angle) / (math.pi / 2) - 1e-6))
    step = sweep_angle / count
    k = 4 / 3 * math.tan(step / 4)

    def at(u, v):
        return cos * rx * u - sin * ry * v + cx, sin * rx * u + cos * ry * v + cy

    out = []
    for i in range(count):
        a, b = start + i * step, start + (i + 1) * step
        out.append((
            *at(math.cos(a) - k * math.sin(a), math.sin(a) + k * math.cos(a)),
            *at(math.cos(b) + k * math.sin(b), math.sin(b) - k * math.cos(b)),
            *at(math.cos(b), math.sin(b)),
        ))
    return out


def parse_path(text):
    """SVG path data as absolute [(verb, coords)] with only M, L, C and Z."""
    tokens = TOKEN.findall(text)
    out, i = [], 0
    x = y = sx = sy = 0.0
    control = None
    command = None
    while i < len(tokens):
        if tokens[i].isalpha():
            command = tokens[i]
            i += 1
        if command is None:
            raise ValueError(f"path data starts without a command: {text}")
        upper, relative = command.upper(), command.islower()
        n = ARITY[upper]
        args = [float(t) for t in tokens[i:i + n]]
        if len(args) != n:
            raise ValueError(f"short '{command}' in: {text}")
        i += n
        ox, oy = (x, y) if relative else (0.0, 0.0)
        next_control = None
        if upper == "Z":
            out.append(("Z", ()))
            x, y = sx, sy
        elif upper == "M":
            x, y = args[0] + ox, args[1] + oy
            sx, sy = x, y
            out.append(("M", (x, y)))
            command = "l" if relative else "L"
        elif upper in "LHV":
            if upper == "L":
                x, y = args[0] + ox, args[1] + oy
            elif upper == "H":
                x = args[0] + ox
            else:
                y = args[0] + oy
            out.append(("L", (x, y)))
        elif upper in "CS":
            points = [a + (ox if k % 2 == 0 else oy) for k, a in enumerate(args)]
            if upper == "S":
                first = (2 * x - control[0], 2 * y - control[1]) if control else (x, y)
                points = [*first, *points]
            out.append(("C", tuple(points)))
            next_control = (points[2], points[3])
            x, y = points[4], points[5]
        elif upper == "A":
            ex, ey = args[5] + ox, args[6] + oy
            for cubic in arc_to_cubics(x, y, args[0], args[1], args[2], bool(args[3]), bool(args[4]), ex, ey):
                out.append(("C", cubic))
            x, y = ex, ey
        control = next_control
    return out


def circle(x, y, r):
    return f"M{x + r} {y}A{r} {r} 0 1 1 {x - r} {y}A{r} {r} 0 1 1 {x + r} {y}Z"


def rounded(x, y, w, h, r):
    r = min(r, w / 2, h / 2)
    return (f"M{x + r} {y}H{x + w - r}A{r} {r} 0 0 1 {x + w} {y + r}V{y + h - r}A{r} {r} 0 0 1 {x + w - r} {y + h}"
            f"H{x + r}A{r} {r} 0 0 1 {x} {y + h - r}V{y + r}A{r} {r} 0 0 1 {x + r} {y}Z")


def transform(path, dx, dy, k):
    return [(v, tuple(c * k + (dx if i % 2 == 0 else dy) for i, c in enumerate(cs))) for v, cs in path]


def expand(name, symbols, seen=()):
    """A symbol's ops: (cut, kind, alpha, width, path)."""
    if name in seen:
        raise ValueError(f"symbol '{name}' uses itself")
    if name not in symbols:
        raise ValueError(f"unknown symbol '{name}' used by '{seen[-1] if seen else ''}'")
    entry = symbols[name]
    if isinstance(entry, str):
        return expand(entry, symbols, (*seen, name))
    ops = []
    for text in entry:
        head, _, rest = text.partition(" ")
        cut = head.startswith("-")
        head, _, alpha = head.lstrip("-").partition("@")
        alpha = float(alpha) if alpha else 1.0
        words = rest.split()
        if head == "use":
            dx, dy, k = (float(w) for w in words[1:4]) if len(words) > 1 else (0.0, 0.0, 1.0)
            for c, kind, a, w, path in expand(words[0], symbols, (*seen, name)):
                ops.append((c or cut, kind, a * alpha, w * k, transform(path, dx, dy, k)))
        elif head == "slash":
            ops.append((True, "line", 1.0, 1.9, parse_path("M3.9 1.7 14.6 12.4")))
            ops.append((False, "line", 1.0, 1.8, parse_path("M2.6 2.6 13.4 13.4")))
        elif head == "dot":
            ops.append((cut, "fill", alpha, 0.0, parse_path(circle(*map(float, words)))))
        elif head == "ring":
            ops.append((cut, "line", alpha, float(words[0]), parse_path(circle(*map(float, words[1:])))))
        elif head == "box":
            ops.append((cut, "fill", alpha, 0.0, parse_path(rounded(*map(float, words)))))
        elif head == "frame":
            ops.append((cut, "line", alpha, float(words[0]), parse_path(rounded(*map(float, words[1:])))))
        elif head == "fill":
            ops.append((cut, "fill", alpha, 0.0, parse_path(rest)))
        elif head in ("line", "soft"):
            width, _, data = rest.partition(" ")
            ops.append((cut, head, alpha, float(width), parse_path(data)))
        else:
            raise ValueError(f"symbol '{name}': unknown op '{head}'")
    return ops


def number(v):
    return f"{v:.3f}".rstrip("0").rstrip(".") or "0"


def svg(name, ops):
    out, serial = "", 0
    for cut, kind, alpha, width, path in ops:
        d = "".join(v + " ".join(number(c) for c in cs) for v, cs in path)
        ink = "#000" if cut else "currentColor"
        fill = "none" if kind == "line" else ink
        stroke = "" if kind == "fill" else f' stroke="{ink}" stroke-width="{width:g}" stroke-linecap="round" stroke-linejoin="round"'
        fade = f' opacity="{alpha:g}"' if alpha != 1.0 else ""
        shape = f'<path d="{d}" fill="{fill}"{stroke}{fade}/>'
        if cut:
            serial += 1
            mask = f"s-{name}-{serial}"
            out = (f'<mask id="{mask}" maskUnits="userSpaceOnUse" x="-2" y="-2" width="20" height="20">'
                   f'<rect x="-2" y="-2" width="20" height="20" fill="#fff"/>{shape}</mask><g mask="url(#{mask})">{out}</g>')
        else:
            out += shape
    return out


def header(symbols, codepoints, out):
    verbs, coords, ops, rows = [], [], [], []
    for name in symbols:
        if name not in codepoints:
            continue
        first = len(ops)
        for cut, kind, alpha, width, path in expand(name, symbols):
            ops.append(f"{{{len(verbs)}u, {len(coords)}u, {len(path)}u, {KINDS[kind]}u, {int(cut)}u, "
                       f"{alpha:.3f}F, {width / GRID:.5f}F}}")
            for verb, points in path:
                verbs.append(f"'{verb}'")
                coords += [f"{c / GRID:.5f}F" for c in points]
        rows.append((codepoints[name], first, len(ops) - first))
    rows.sort()

    def table(items, per_line):
        return "".join("      " + ", ".join(items[i:i + per_line]) + ",\n" for i in range(0, len(items), per_line))

    with open(out, "w", encoding="utf-8") as f:
        f.write("// Generated by gen-symbols.py from symbols.toml. Do not edit.\n#pragma once\n\n")
        f.write("#include <array>\n#include <cstdint>\n#include <string_view>\n\n// Coordinates and widths are in ems.\nnamespace symbol_data {\n\n")
        f.write("  struct Op {\n    std::uint32_t verb;\n    std::uint32_t coord;\n    std::uint16_t verbCount;\n")
        f.write("    std::uint8_t kind; // 0 fill, 1 line, 2 fill with a round outline\n    std::uint8_t cut;\n")
        f.write("    float alpha;\n    float width;\n  };\n\n")
        f.write("  struct Entry {\n    std::uint32_t codepoint;\n    std::uint32_t op;\n    std::uint32_t opCount;\n  };\n\n")
        f.write(f"  inline constexpr std::array<char, {len(verbs)}> kVerbs{{\n{table(verbs, 20)}  }};\n\n")
        f.write(f"  inline constexpr std::array<float, {len(coords)}> kCoords{{\n{table(coords, 10)}  }};\n\n")
        f.write(f"  inline constexpr std::array<Op, {len(ops)}> kOps{{{{\n{table(ops, 2)}  }}}};\n\n")
        f.write(f"  inline constexpr std::array<Entry, {len(rows)}> kEntries{{{{\n")
        f.write(table([f"{{0x{c:X}u, {o}u, {n}u}}" for c, o, n in rows], 4))
        f.write("  }};\n\n")
        own = [f'{{"{name}", 0x{codepoints[name]:X}u}}' for name in symbols if name.startswith(OWN_PREFIX)]
        f.write("  struct Name {\n    std::string_view name;\n    std::uint32_t codepoint;\n  };\n\n")
        f.write("  // Symbols with no Tabler counterpart.\n")
        f.write(f"  inline constexpr std::array<Name, {len(own)}> kOwnNames{{{{\n{table(own, 2)}  }}}};\n\n")
        f.write("} // namespace symbol_data\n")


def main():
    svg_mode = sys.argv[1] == "--svg"
    with open(sys.argv[2 if svg_mode else 1], "rb") as f:
        symbols = tomllib.load(f)["symbols"]
    if svg_mode:
        json.dump({name: svg(name, expand(name, symbols)) for name in symbols}, sys.stdout)
        return
    with open(sys.argv[2], encoding="utf-8") as f:
        tabler = json.load(f)
    own = [name for name in symbols if name.startswith(OWN_PREFIX)]
    unknown = [name for name in symbols if name not in tabler and name not in own and not name.startswith("_")]
    if unknown:
        sys.exit(f"symbols.toml: no such Tabler name: {', '.join(unknown)}")
    codepoints = {name: int(v["codepoint"][2:], 16) for name, v in tabler.items()}
    header(symbols, codepoints | {name: OWN_CODEPOINT + i for i, name in enumerate(own)}, sys.argv[3])


if __name__ == "__main__":
    main()
