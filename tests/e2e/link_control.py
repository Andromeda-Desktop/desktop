"""Click a named, role-matched control in the real Link window (headless output: 1280x720)."""

import subprocess
import sys
import time
from pathlib import Path

import gi

gi.require_version("Atspi", "2.0")
from gi.repository import Atspi, GLib  # noqa: E402


def role_id(selector):
    # libatspi derives standard role names from its own version, not the
    # application's GetRoleName. Role 43 is called "button" or "push button".
    if selector == "push button":
        return Atspi.Role.BUTTON if hasattr(Atspi.Role, "BUTTON") else Atspi.Role.PUSH_BUTTON
    return {"entry": Atspi.Role.ENTRY, "label": Atspi.Role.LABEL}[selector]


def descend(node):
    if node is not None:
        yield node
        for i in range(node.get_child_count()):
            yield from descend(node.get_child_at_index(i))


def main():
    role, label, sx, sy, sw, sh, pointer, report = sys.argv[1:]
    wanted = role_id(role)
    x, y, w, h = map(int, (sx, sy, sw, sh))
    end = time.monotonic() + 12
    last = []
    while time.monotonic() < end:
        tree = []
        try:
            desktop = Atspi.get_desktop(0)
            for i in range(desktop.get_child_count()):
                app = desktop.get_child_at_index(i)
                if not app:
                    continue
                app_name = app.get_name()
                tree.append(f"application: {app_name}")
                if app_name != "Link":
                    continue
                for n in descend(app):
                    name, r = n.get_name(), n.get_role()
                    tree.append(f"{n.get_role_name()} ({int(r)}): {name}")
                    if r != wanted or name != label or not n.get_state_set().contains(Atspi.StateType.SHOWING):
                        continue
                    rect = n.get_extents(Atspi.CoordType.WINDOW)
                    px, py = rect.x + rect.width // 2, rect.y + rect.height // 2
                    if rect.width <= 0 or rect.height <= 0:
                        continue
                    if 0 <= px < w and 0 <= py < h:
                        subprocess.run([pointer, "1280", "720", "move", str(x + px), str(y + py), "click", "272"], check=True)
                        return
                    if py >= h:
                        # The Home sheet and Waiting feed scroll independently from the sidebar.
                        subprocess.run([pointer, "1280", "720", "move", str(x + min(w - 2, max(1, px))),
                                        str(y + h * 3 // 4), "notch", "3"], check=True)
            last = tree
        except GLib.Error as exc:
            # The tree can be replaced while a new notification arrives.
            last = tree + [str(exc)]
        time.sleep(0.2)
    dump = "\n".join(last) or "(no accessibility roots)"
    Path(report).write_text(dump + "\n")
    # The hosted runner retains this test log even when it does not archive report.
    print(dump, file=sys.stderr)
    sys.exit(f"missing {role} {label!r} in mapped Link window; see {report}")


if __name__ == "__main__":
    main()
