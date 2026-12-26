#!/usr/bin/env python3
"""Summarize one process's diagnostic renderer log at a live snapshot.

Owned texture bytes are logical texel payloads (requested mip levels), not driver
residency. Imported buffers, EGL swapchain, shader/command BOs, alignment and
driver caches are deliberately not added. PROGMEM counts program objects, not
bytes. Capture the log from launch to the snapshot, not after process exit.
"""
import argparse
from collections import Counter, defaultdict
import io
import json
import re
import sys


def mip_bytes(w, h, bpp, mip):
    total = w * h * bpp
    while mip and (w > 1 or h > 1):
        w, h = max(1, w // 2), max(1, h // 2)
        total += w * h * bpp
    return total


def summarize(lines, through=None):
    textures = {}
    programs = {}
    builds = defaultdict(list)
    errors = []
    orphan_events = 0
    fonts = set()
    owned = peak = 0
    for line_no, line in enumerate(lines, 1):
        if through is not None and line_no > through:
            break
        if line.startswith("FONTMEM "):
            match = re.fullmatch(r'FONTMEM requested="([^"]*)" actual="([^"]*)" symbol=(U\+[0-9A-F]+) explicit_family=([01])', line.rstrip("\n"))
            if match:
                fonts.add(match.groups())
            else:
                errors.append(f"line {line_no}: malformed font record")
            continue
        if not (line.startswith("TEXMEM ") or line.startswith("PROGMEM ")):
            continue
        typ, action, *fields = line.split()
        kv = dict(word.split("=", 1) for word in fields if "=" in word)
        try:
            if typ == "TEXMEM":
                gen = int(kv["gen"])
                key = (gen, int(kv["id"])) if "id" in kv else None
                if action == "alloc":
                    if key in textures:
                        raise ValueError("allocation overwrites live texture")
                    w, h = int(kv["w"]), int(kv["h"])
                    if w < 1 or h < 1:
                        raise ValueError("nonpositive size")
                    imp = kv["kind"] == "import"
                    size = 0 if imp else mip_bytes(w, h, int(kv["bpp"]), int(kv["mip"]))
                    textures[key] = {"kind": kv["kind"], "role": kv["kind"], "w": w, "h": h,
                                     "bytes": size, "imported": imp, "placed": 0,
                                     "max_x": 0, "max_y": 0, "glyph_slots": 0}
                    owned += size
                    peak = max(peak, owned)
                elif action == "free":
                    if key not in textures:
                        raise ValueError("free of untracked texture")
                    owned -= textures.pop(key)["bytes"]
                elif action == "clear":
                    gone = [k for k in textures if k[0] == gen]
                    if len(gone) != int(kv["count"]):
                        errors.append(f"line {line_no}: clear count {kv['count']} != observed {len(gone)}")
                    for k in gone:
                        owned -= textures.pop(k)["bytes"]
                elif action == "role":
                    entry = textures[key]
                    entry["role"] = kv["role"]
                    if "page" in kv:
                        entry["page"] = int(kv["page"])
                    if "cpu_bytes" in kv:
                        entry["cpu_bytes"] = int(kv["cpu_bytes"])
                elif action == "atlas_place":
                    entry = textures[key]
                    if entry.get("page") != int(kv["page"]):
                        raise ValueError("atlas placement generation mismatch")
                    x, y, w, h = map(int, (kv["x"], kv["y"], kv["w"], kv["h"]))
                    if min(x, y, w, h) < 0 or x + w > entry["w"] or y + h > entry["h"]:
                        raise ValueError("atlas placement outside page")
                    entry["placed"] += w*h
                    entry["glyph_slots"] += 1
                    entry["max_x"] = max(entry["max_x"], x+w)
                    entry["max_y"] = max(entry["max_y"], y+h)
                else:
                    raise ValueError("unknown texture event")
            else:
                if action == "group_reset":
                    programs.clear()
                    continue
                value = int(kv["id"])
                if action == "alloc":
                    if value in programs:
                        raise ValueError("program name reused without release/reset")
                    programs[value] = {"origin": kv["kind"], "adopted": False, "orphan": False}
                    builds[kv["kind"]].append(float(kv["ms"]))
                elif action == "adopt":
                    programs[value]["adopted"] = True
                elif action == "orphan":
                    programs[value]["orphan"] = True
                    orphan_events += 1
                elif action in ("delete", "forget"):
                    # destroy() logs delete then forget; failed link can also delete an unrecorded id.
                    programs.pop(value, None)
                else:
                    raise ValueError("unknown program event")
        except (KeyError, ValueError) as exc:
            errors.append(f"line {line_no}: {typ} {action}: {exc}")
    roles = defaultdict(lambda: {"count": 0, "logical_bytes": 0, "imports": 0})
    atlas_pages = []
    for (gen, ident), entry in textures.items():
        role = roles[entry["role"]]
        role["count"] += 1
        role["logical_bytes"] += entry["bytes"]
        role["imports"] += int(entry["imported"])
        if entry["role"] in ("text_atlas", "terminal_atlas"):
            atlas_pages.append({"gen": gen, "id": ident, **entry,
                                "padded_occupancy": round(entry["placed"] / (entry["w"]*entry["h"]), 5)})
    live_programs = Counter("unused_preload" if p["orphan"] else
                            ("adopted_preload" if p["adopted"] else p["origin"])
                            for p in programs.values())
    return {"logical_owned_texture_bytes": owned, "peak_logical_owned_texture_bytes": peak,
            "live_texture_roles": dict(sorted(roles.items())), "active_atlases": atlas_pages,
            "live_program_counts": dict(live_programs),
            "program_link_events": {k: {"count": len(v), "sum_ms": round(sum(v), 3), "max_ms": max(v)}
                                    for k, v in builds.items()},
            "unused_preload_orphan_events": orphan_events,
            "font_family_diffs": [{"requested": a, "actual": b, "symbol": cp, "explicit_family": styled == "1"}
                                  for a, b, cp, styled in sorted(fonts)],
            "accounting_errors": errors}


def self_test():
    log = """TEXMEM alloc gen=1 id=3 kind=upload w=4 h=2 bpp=4 mip=1
TEXMEM alloc gen=1 id=4 kind=upload w=4 h=4 bpp=1 mip=0
TEXMEM role gen=1 id=4 role=text_atlas page=2 size=4 bpp=1
TEXMEM atlas_place gen=1 id=4 page=2 x=0 y=0 w=2 h=3
TEXMEM alloc gen=1 id=5 kind=import w=1920 h=1080 pitch=7680 fourcc=0
TEXMEM alloc gen=1 id=6 kind=empty w=2 h=2 bpp=4 mip=0
TEXMEM role gen=1 id=6 role=framebuffer w=2 h=2
TEXMEM role gen=1 id=6 role=layer w=2 h=2
PROGMEM alloc id=10 kind=preload ms=3.2
PROGMEM adopt id=10 kind=preloaded ms=0.01
PROGMEM alloc id=11 kind=preload ms=2.9
PROGMEM orphan id=11 kind=unused_preload ms=0
PROGMEM alloc id=12 kind=source ms=12
PROGMEM delete id=12 kind=owned ms=0
PROGMEM forget id=12 kind=owned ms=0
TEXMEM free gen=1 id=3
"""
    result = summarize(io.StringIO(log))
    assert not result["accounting_errors"]
    assert result["logical_owned_texture_bytes"] == 32
    assert result["peak_logical_owned_texture_bytes"] == 76
    assert result["active_atlases"][0]["padded_occupancy"] == 0.375
    assert result["live_texture_roles"]["import"]["logical_bytes"] == 0
    assert result["live_program_counts"] == {"adopted_preload": 1, "unused_preload": 1}
    tail = "TEXMEM clear gen=1 count=3 reason=cleanup\nPROGMEM group_reset reason=root_recreate\n"
    end = summarize(io.StringIO(log + tail))
    assert not end["accounting_errors"] and end["logical_owned_texture_bytes"] == 0
    assert not end["live_program_counts"]
    assert summarize(io.StringIO(log + tail), through=16) == result
    font = 'FONTMEM requested="Inter" actual="Noto Sans CJK" symbol=U+2713 explicit_family=0\n'
    f = summarize(io.StringIO(font + font))
    assert not f["accounting_errors"] and len(f["font_family_diffs"]) == 1
    assert f["font_family_diffs"][0]["symbol"] == "U+2713"
    print("renderer inventory accounting self-test passed")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", nargs="?")
    parser.add_argument("--through", type=int, help="inclusive line number of a live snapshot")
    parser.add_argument("--self-test", action="store_true")
    args = parser.parse_args()
    if args.self_test:
        self_test()
        return
    if not args.log:
        parser.error("a single-process log is required")
    with open(args.log, encoding="utf-8", errors="replace") as f:
        result = summarize(f, args.through)
    print(json.dumps(result, indent=2))
    if result["accounting_errors"]:
        sys.exit(1)


if __name__ == "__main__":
    main()
