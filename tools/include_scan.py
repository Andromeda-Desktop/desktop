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


def class_part(path: Path, src: Path, headers: set[str]) -> str:
    """The class a file belongs to: `cursor_touch.cpp` and `cursor_internal.h` are part of `cursor.h`."""
    unit = path.relative_to(src).with_suffix("").as_posix()
    folder, slash, name = unit.rpartition("/")
    name = name.removesuffix("_internal")
    whole = name
    while folder + slash + name not in headers:
        name, cut, _ = name.rpartition("_")
        if not cut:
            return folder + slash + whole
    return folder + slash + name


def scan_parts(src: Path) -> tuple[Edges, set[str]]:
    """Includes between classes, each named by its file alone, so a move to another folder is no change."""
    src = src.resolve()
    files = [
        path
        for path in src.rglob("*")
        if path.suffix in (".cpp", ".h") and path.resolve().is_relative_to(src)
    ]
    headers = {path.relative_to(src).with_suffix("").as_posix() for path in files if path.suffix == ".h"}
    parts = {path: class_part(path, src, headers) for path in files}
    named = collections.Counter(part.rpartition("/")[2] for part in set(parts.values()))

    def label(part: str) -> str:
        short = part.rpartition("/")[2]
        return short if named[short] == 1 else part

    edges: Edges = collections.Counter()
    for path in files:
        for name in INCLUDE.findall(path.read_text(encoding="utf-8")):
            target = src / name
            if target in parts and parts[target] != parts[path]:
                edges[label(parts[path]), label(parts[target])] += 1
    return edges, {label(part) for part in parts.values()}
