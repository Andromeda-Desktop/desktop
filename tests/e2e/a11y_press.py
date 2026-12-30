#!/usr/bin/env python3
"""Usage: a11y_press.py <name> [tree-file]: does the first action of the control called <name> in the shell's windows.

$A11Y_APP names another program than the shell, $A11Y_ROLE the role the control must have ("list item").
Waits up to 10 seconds for it to show; writes the last tree it saw to tree-file when it never does.
"""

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
    name = sys.argv[1]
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
                if top is not None:
                    walk(top, 0, rows)
        for node, _ in rows:
            if (
                (node.get_name() or "") == name
                and node.get_role_name() not in LAYOUT
                and os.environ.get("A11Y_ROLE", node.get_role_name()) == node.get_role_name()
                and node.get_n_actions() > 0
                and node.get_state_set().contains(Atspi.StateType.SHOWING)
                and node.do_action(0)
            ):
                return 0
        time.sleep(0.2)
    if len(sys.argv) > 2:
        with open(sys.argv[2], "w", encoding="utf-8") as tree:
            for node, depth in rows:
                tree.write(f"{'  ' * depth}{node.get_role_name()} {node.get_name()!r}\n")
    print(f"FAIL: nothing called {name!r} to press", file=sys.stderr)
    return 1


sys.exit(main())
