#!/usr/bin/env python3
"""Usage: a11y_press.py <name> [tree-file]: does the first action of the control called <name> in the shell's windows.

$A11Y_APP names another program than the shell, $A11Y_ROLE the role the control must have ("list item").
--window restricts the search to a named top-level surface.
--center prints the showing control center in window coordinates, without invoking it.
--checked waits for the control to report CHECKED; neither option changes state.
Waits up to 10 seconds for it to show; writes the last tree it saw to tree-file when it never does.
"""

import argparse
import os
import sys
import time

import gi

gi.require_version("Atspi", "2.0")
from gi.repository import Atspi  # noqa: E402

LAYOUT = {"label", "static", "panel", "filler", "image"}


def walk(node, depth, out):
    out.append((node, depth))
    for i in range(node.get_child_count()):
        child = node.get_child_at_index(i)
        if child is not None:
            walk(child, depth + 1, out)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("name")
    parser.add_argument("tree_file", nargs="?")
    parser.add_argument("--window", help="only search this top-level surface")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--center", action="store_true")
    mode.add_argument("--checked", action="store_true")
    args = parser.parse_args()
    name = args.name
    deadline = time.monotonic() + 10
    rows = []
    while time.monotonic() < deadline:
        desktop = Atspi.get_desktop(0)
        rows = []
        for i in range(desktop.get_child_count()):
            app = desktop.get_child_at_index(i)
            if app is None or app.get_name() != os.environ.get("A11Y_APP", "andromeda-shell"):
                continue
            # The newest window first: a menu that is open wins over a bar widget of the same name.
            for window in reversed(range(app.get_child_count())):
                top = app.get_child_at_index(window)
                if top is not None and (not args.window or top.get_name() == args.window):
                    walk(top, 0, rows)
        for node, _ in rows:
            if (
                (node.get_name() or "") == name
                and node.get_role_name() not in LAYOUT
                and os.environ.get("A11Y_ROLE", node.get_role_name()) == node.get_role_name()
                and node.get_n_actions() > 0
                and node.get_state_set().contains(Atspi.StateType.SHOWING)
            ):
                if args.center:
                    rect = node.get_extents(Atspi.CoordType.WINDOW)
                    if rect.width > 0 and rect.height > 0:
                        print(rect.x + rect.width // 2, rect.y + rect.height // 2)
                        return 0
                elif args.checked:
                    if node.get_state_set().contains(Atspi.StateType.CHECKED):
                        return 0
                elif node.do_action(0):
                    return 0
        time.sleep(0.2)
    if args.tree_file:
        with open(args.tree_file, "w", encoding="utf-8") as tree:
            for node, depth in rows:
                tree.write(f"{'  ' * depth}{node.get_role_name()} {node.get_name()!r}\n")
    expected = "checked" if args.checked else "clickable" if args.center else "pressable"
    print(f"FAIL: no {expected} control called {name!r}", file=sys.stderr)
    return 1


sys.exit(main())
