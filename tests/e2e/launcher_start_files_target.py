#!/usr/bin/env python3
"""Find the real Start footer button. Return its center in layer-local coordinates."""
import sys
import time

import gi

gi.require_version("Atspi", "2.0")
from gi.repository import Atspi


def descendants(node):
    if node is None:
        return
    yield node
    for i in range(node.get_child_count()):
        yield from descendants(node.get_child_at_index(i))


deadline = time.monotonic() + 5
while time.monotonic() < deadline:
    desktop = Atspi.get_desktop(0)
    for i in range(desktop.get_child_count()):
        application = desktop.get_child_at_index(i)
        if application is None or application.get_name() != "andromeda-shell":
            continue
        visible = [
            node
            for node in descendants(application)
            if node.get_state_set().contains(Atspi.StateType.SHOWING)
        ]
        target = next(
            (node for node in visible if node.get_role() == Atspi.Role.PUSH_BUTTON and node.get_name() == "Files"),
            None,
        )
        if target is None:
            continue
        if any((node.get_name() or "").startswith(("AAA W07", "ZZZ W07")) for node in visible):
            sys.exit("FAIL: file manager is still present in the filtered Start results")
        rect = target.get_component_iface().get_extents(Atspi.CoordType.WINDOW)
        if rect.width > 0 and rect.height > 0:
            print(rect.x + rect.width // 2, rect.y + rect.height // 2)
            sys.exit(0)
    time.sleep(0.1)
sys.exit("FAIL: Windows Start Files footer button not found")
