#!/usr/bin/env python3
"""Fail when a shell component includes one it may not use (the layers are the [shell] table of docs/modules.toml).

services -> chrome -> features -> app: a component includes its own layer and the ones before it, a feature never
includes another feature, and services and chrome hold no include loops. A component the table does not name is a feature.
Today's violations are in tools/shell-layers-allow.txt as "from to count"; a count may only fall.
--update rewrites the list after a count fell; it refuses when any count rose.
"""

import collections
import re
import sys
import tomllib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SRC = ROOT / "shell/src"
ALLOW = ROOT / "tools/shell-layers-allow.txt"
LAYERS = ("services", "chrome", "features", "app")
INCLUDE = re.compile(r'^\s*#\s*include "([^"]+)"', re.M)

Edges = dict[tuple[str, str], int]


def component(path: Path) -> str:
    parts = path.relative_to(SRC).parts
    if len(parts) == 1:
        return "app"
    return "/".join(parts[:2]) if parts[0] == "shell" and len(parts) > 2 else parts[0]


def scan() -> Edges:
    edges: Edges = collections.Counter()
    for path in SRC.rglob("*"):
        if path.suffix not in (".cpp", ".h"):
            continue
        for name in INCLUDE.findall(path.read_text(encoding="utf-8")):
            target = SRC / name
            # A linked folder (motion) belongs to a library, not to the shell.
            if not target.is_file() or not target.resolve().is_relative_to(SRC):
                continue
            if component(target) != component(path):
                edges[component(path), component(target)] += 1
    return edges


def reachable(start: str, edges: Edges) -> set[str]:
    seen, todo = set(), [start]
    while todo:
        here = todo.pop()
        for source, target in edges:
            if source == here and target not in seen:
                seen.add(target)
                todo.append(target)
    return seen


def violations(edges: Edges, layer_of: dict[str, int]) -> Edges:
    features = LAYERS.index("features")
    layer = {c: layer_of.get(c, features) for edge in edges for c in edge}
    found = {}
    for number in range(len(LAYERS)):
        inside = {e: n for e, n in edges.items() if layer[e[0]] == layer[e[1]] == number}
        reach = {c: reachable(c, inside) for c in {source for source, _ in inside}}
        for (source, target), count in inside.items():
            if number == features or source in reach.get(target, ()):
                found[source, target] = count
    return found | {(s, t): n for (s, t), n in edges.items() if layer[t] > layer[s]}


def load() -> Edges:
    if not ALLOW.exists():
        return {}
    rows = [line.split() for line in ALLOW.read_text().splitlines() if line and not line.startswith("#")]
    return {(source, target): int(count) for source, target, count in rows}


def main() -> int:
    table = tomllib.loads((ROOT / "docs/modules.toml").read_text())["shell"]
    layer_of = {name: LAYERS.index(layer) for layer, names in table.items() for name in names}
    edges = scan()
    known = {component(p) for p in SRC.rglob("*") if p.suffix in (".cpp", ".h")}
    if gone := sorted(layer_of.keys() - known):
        print(f"shell-layers: docs/modules.toml names components that do not exist: {', '.join(gone)}")
        return 1
    found, allow = violations(edges, layer_of), load()
    rose = {e: n for e, n in found.items() if n > allow.get(e, 0)}
    first = not ALLOW.exists() and "--update" in sys.argv
    if rose and not first:
        for (source, target), count in sorted(rose.items()):
            print(f"shell-layers: {source} -> {target} x{count} (allowed {allow.get((source, target), 0)})")
        print("shell-layers: move what both need down a layer, or pass it in from app (layers: docs/modules.toml)")
        return 1
    if "--update" in sys.argv:
        rows = [f"{source} {target} {count}\n" for (source, target), count in sorted(found.items())]
        head = "# shell-layers allowlist: from to count. Counts only fall; tools/shell-layers.py --update.\n"
        ALLOW.write_text(head + "".join(rows))
    elif any(found.get(e, 0) < n for e, n in allow.items()):
        print("shell-layers: counts fell; run tools/shell-layers.py --update")
        return 1
    print(f"shell-layers: ok, {len(found)} allowlisted edges, {sum(found.values())} includes")
    return 0


sys.exit(main())
