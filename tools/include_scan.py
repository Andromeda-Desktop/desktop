"""Shared include-graph scanner for shell-layers.py and include-loops.py."""

import collections
import re
from pathlib import Path

INCLUDE = re.compile(r'^\s*#\s*include "([^"]+)"', re.M)

Edges = dict[tuple[str, str], int]


def component(
    path: Path,
    src: Path,
    *,
    root_component: str = "app",
    nested: tuple[str, ...] = (),
) -> str:
    parts = path.relative_to(src).parts
    if len(parts) == 1:
        return root_component
    return "/".join(parts[:2]) if parts[0] in nested and len(parts) > 2 else parts[0]


def scan(
    src: Path,
    *,
    root_component: str = "app",
    nested: tuple[str, ...] = (),
) -> tuple[Edges, set[str]]:
    src = src.resolve()
    edges: Edges = collections.Counter()
    components: set[str] = set()
    for path in src.rglob("*"):
        if path.suffix not in (".cpp", ".h") or not path.resolve().is_relative_to(src):
            continue
        owner = component(path, src, root_component=root_component, nested=nested)
        components.add(owner)
        for name in INCLUDE.findall(path.read_text(encoding="utf-8")):
            target = src / name
            # A linked folder or file (motion, core/log.h) belongs to its own library, not to this module.
            if not target.is_file() or not target.resolve().is_relative_to(src):
                continue
            callee = component(target.resolve(), src, root_component=root_component, nested=nested)
            if callee != owner:
                edges[owner, callee] += 1
    return edges, components
