#!/usr/bin/env python3
"""Fail when a component include loop in shell, compositor or andromeda-ui forms, grows or merges.

The compositor counts its classes too: folders without a loop can still hold classes that include each other.

Today's loops and their members are in tools/include-loops-allow.txt; loops may only shrink.
--update rewrites the list after a loop shrank; it refuses when any loop grew or formed.
--print shows each loop's members and the cheapest edges to cut to split it.
"""

import collections
import sys
from pathlib import Path

from include_scan import Edges, scan, scan_parts

ROOT = Path(__file__).resolve().parent.parent
ALLOW = ROOT / "tools/include-loops-allow.txt"
TREES = (
    ("shell", "shell/src", "app", ("shell",)),
    ("compositor", "compositor/src", "(root)", ()),
    ("andromeda-ui", "andromeda-ui/src", "(root)", ()),
)
PART_TREES = (("compositor-files", "compositor/src"),)

Loops = dict[str, list[frozenset[str]]]


def find_loops(edges: Edges, components: set[str]) -> list[frozenset[str]]:
    adj: dict[str, list[str]] = collections.defaultdict(list)
    for source, target in edges:
        adj[source].append(target)
    index: dict[str, int] = {}
    low: dict[str, int] = {}
    stack: list[str] = []
    on_stack: set[str] = set()
    loops: list[frozenset[str]] = []
    next_index = 0
    for start in sorted(components):
        if start in index:
            continue
        call = [(start, iter(sorted(adj[start])))]
        index[start] = low[start] = next_index
        next_index += 1
        stack.append(start)
        on_stack.add(start)
        while call:
            node, children = call[-1]
            try:
                child = next(children)
            except StopIteration:
                call.pop()
                if call:
                    parent = call[-1][0]
                    low[parent] = min(low[parent], low[node])
                if low[node] == index[node]:
                    group = []
                    while True:
                        member = stack.pop()
                        on_stack.discard(member)
                        group.append(member)
                        if member == node:
                            break
                    if len(group) > 1:
                        loops.append(frozenset(group))
                continue
            if child not in index:
                index[child] = low[child] = next_index
                next_index += 1
                stack.append(child)
                on_stack.add(child)
                call.append((child, iter(sorted(adj[child]))))
            elif child in on_stack:
                low[node] = min(low[node], index[child])
    return sorted(loops, key=lambda c: (-len(c), sorted(c)))


def load(path: Path) -> Loops:
    loops: Loops = collections.defaultdict(list)
    if not path.exists():
        return loops
    current = ""
    members: list[str] = []
    for raw in path.read_text(encoding="utf-8").splitlines():
        if not raw or raw.startswith("#"):
            continue
        if raw[0].isspace():
            members.append(raw.strip())
        else:
            if current:
                loops[current].append(frozenset(members))
            current, _size = raw.split()
            members = []
    if current:
        loops[current].append(frozenset(members))
    return loops


def save(path: Path, loops: Loops) -> None:
    lines = [
        "# include-loops allowlist: each loop is '<module> <count>' followed by its members. "
        "Loops only shrink; tools/include-loops.py --update.\n"
    ]
    for module in loops:
        for group in loops[module]:
            lines.append(f"{module} {len(group)}\n")
            for member in sorted(group):
                lines.append(f"  {member}\n")
    path.write_text("".join(lines), encoding="utf-8")


def compare(allowed: Loops, found: Loops) -> tuple[list[str], bool]:
    errors = []
    shrank = False
    for module in sorted(allowed.keys() | found.keys()):
        old_loops = allowed.get(module, [])
        new_loops = found.get(module, [])
        for loop in new_loops:
            touched = [old for old in old_loops if old & loop]
            if not touched:
                errors.append(f"{module}: new loop ({len(loop)}): {', '.join(sorted(loop))}")
            elif len(touched) == 1:
                added = sorted(loop - touched[0])
                if added:
                    errors.append(
                        f"{module}: loop grew, added {', '.join(added)} "
                        f"(now {len(loop)}: {', '.join(sorted(loop))})"
                    )
            else:
                parts = " + ".join("{" + ", ".join(sorted(old)) + "}" for old in touched)
                covered = set().union(*touched)
                added = sorted(loop - covered)
                extra = f" and added {', '.join(added)}" if added else ""
                errors.append(f"{module}: loops merged ({parts}){extra} (now {len(loop)}: {', '.join(sorted(loop))})")
        if set(new_loops) != set(old_loops):
            shrank = True
    return errors, shrank and not errors


def min_st_cut(
    members: list[str],
    internal: Edges,
    source: str,
    sink: str,
) -> tuple[int, list[tuple[tuple[str, str], int]], int]:
    idx = {name: i for i, name in enumerate(members)}
    cap: list[dict[int, int]] = [collections.defaultdict(int) for _ in members]
    for (u, v), weight in internal.items():
        cap[idx[u]][idx[v]] += weight
    si, ti = idx[source], idx[sink]
    while True:
        parent = [-1] * len(members)
        parent[si] = si
        queue = collections.deque([si])
        while queue and parent[ti] == -1:
            u = queue.popleft()
            for v, remaining in cap[u].items():
                if remaining > 0 and parent[v] == -1:
                    parent[v] = u
                    queue.append(v)
        if parent[ti] == -1:
            break
        flow = min(
            cap[parent[v]][v]
            for v in _walk(parent, si, ti)
        )
        for v in _walk(parent, si, ti):
            u = parent[v]
            cap[u][v] -= flow
            cap[v][u] += flow
    reach = {i for i, p in enumerate(parent) if p != -1}
    cut = [
        ((u, v), weight)
        for (u, v), weight in internal.items()
        if idx[u] in reach and idx[v] not in reach
    ]
    return sum(weight for _, weight in cut), sorted(cut, key=lambda item: (item[1], item[0])), len(reach)


def _walk(parent: list[int], si: int, ti: int):
    v = ti
    while v != si:
        yield v
        v = parent[v]


def best_cuts(
    loop: frozenset[str],
    edges: Edges,
    limit: int = 5,
) -> list[tuple[int, int, list[tuple[tuple[str, str], int]]]]:
    members = sorted(loop)
    internal = {edge: weight for edge, weight in edges.items() if edge[0] in loop and edge[1] in loop}
    anchor = members[0]
    seen: set[tuple[tuple[str, str], ...]] = set()
    cuts = []
    # Every non-trivial bipartition separates anchor from at least one other member in one direction.
    for other in members[1:]:
        for source, sink in ((anchor, other), (other, anchor)):
            cost, cut, reach_size = min_st_cut(members, internal, source, sink)
            key = tuple(edge for edge, _ in cut)
            if key not in seen:
                seen.add(key)
                cuts.append((cost, min(reach_size, len(members) - reach_size), cut))
    cuts.sort(key=lambda item: (item[0], len(item[2]), -item[1], item[2]))
    return cuts[:limit]


def summary(loops: Loops) -> str:
    total = sum(len(groups) for groups in loops.values())
    parts = [
        f"{module} {', '.join(str(len(g)) for g in groups) if groups else 'none'}"
        for module, groups in loops.items()
    ]
    return f"{total} loops ({'; '.join(parts)})"


def main(
    flags: list[str] | None = None,
    *,
    root: Path = ROOT,
    allow: Path = ALLOW,
    trees: tuple[tuple[str, str, str, tuple[str, ...]], ...] = TREES,
    part_trees: tuple[tuple[str, str], ...] = PART_TREES,
) -> int:
    args = sys.argv[1:] if flags is None else flags
    found: Loops = {}
    graphs: dict[str, tuple[Edges, set[str]]] = {}
    for module, rel, root_component, nested in trees:
        graphs[module] = scan(root / rel, root_component=root_component, nested=nested)
    for module, rel in part_trees:
        graphs[module] = scan_parts(root / rel)
    for module, (edges, components) in graphs.items():
        found[module] = find_loops(edges, components)
    if "--print" in args:
        for module, (edges, components) in graphs.items():
            groups = found[module]
            print(f"{module} ({len(components)} components, {len(groups)} loop{'s' if len(groups) != 1 else ''}):")
            for group in groups:
                print(f"  loop ({len(group)}): {' '.join(sorted(group))}")
                for cost, side, cut in best_cuts(group, edges):
                    text = ", ".join(f"{u} -> {v} x{w}" for (u, v), w in cut)
                    print(f"    cut {cost} include{'s' if cost != 1 else ''} ({side}/{len(group) - side}): {text}")
        return 0
    allowed = load(allow)
    errors, shrank = compare(allowed, found)
    first = not allow.exists() and "--update" in args
    if errors and not first:
        for line in errors:
            print(f"include-loops: {line}")
        print("include-loops: break the new edge; see tools/include-loops.py --print")
        return 1
    if "--update" in args:
        save(allow, found)
    elif shrank:
        print("include-loops: loops shrank; run tools/include-loops.py --update")
        return 1
    print(f"include-loops: ok, {summary(found)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
