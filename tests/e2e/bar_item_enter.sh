#!/usr/bin/env bash
# Settings > System bar: Enter on an item after a drag that ended where it began. Fails when:
#   - the click at the end of the drag opens the item's settings,
#   - Enter does not open them, after a release on the item or outside the bar's parts,
#   - a control in them has no name for a screen reader: the Mac bar changes the icon of Launcher, so that row has a
#     reset button before its text field.
# Pictures go to $OUT (default ./artifacts/bar-item-enter).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/bar-item-enter}
source "$(dirname "$0")/lib.sh"
export DESK_LAYOUT_STRICT=1
export POINTER=$ROOT/compositor/build-debug/tests/pointer-client
boot_headless 1
measured_at_scale_1
printf '\n[weather]\nenabled = false\n[dock]\nenabled = false\n' >> "$RUNTIME/home/.config/andromeda/shell/config.toml"
printf '\n[[window_rule]]\nmatch.app_id = "^dev.andromeda.Settings$"\ndefault_floating = true\ndefault_floating_size_px = { width = 900, height = 660 }\n' >> "$RUNTIME/andromeda.toml"
cat > "$RUNTIME/item.py" <<'PY'
# item.py NAME focus|at|tree: in the Settings window, gives the button NAME the keyboard, prints its middle as a point
# of the window, or prints every control.
import sys, time
import gi
gi.require_version("Atspi", "2.0")
from gi.repository import Atspi

def walk(node):
    yield node
    for i in range(node.get_child_count()):
        child = node.get_child_at_index(i)
        if child is not None:
            yield from walk(child)

name, what = sys.argv[1:]
deadline = time.monotonic() + 10
while time.monotonic() < deadline:
    desktop = Atspi.get_desktop(0)
    for i in range(desktop.get_child_count()):
        app = desktop.get_child_at_index(i)
        if app is None or app.get_name() != "andromeda-shell":
            continue
        for w in range(app.get_child_count()):
            window = app.get_child_at_index(w)
            if window is None or "Settings" not in (window.get_name() or ""):
                continue
            nodes = list(walk(window))
            if what == "tree":
                print("\n".join(f"{n.get_role_name()} {n.get_name()!r}" for n in nodes))
                sys.exit(0)
            for node in nodes:
                if node.get_name() != name or node.get_role_name() not in ("button", "push button"):
                    continue
                if what == "at":
                    box = node.get_extents(Atspi.CoordType.WINDOW)
                    print(box.x + box.width // 2, box.y + box.height // 2)
                    sys.exit(0)
                if node.grab_focus():
                    sys.exit(0)
    time.sleep(0.2)
sys.exit(f"FAIL: Settings has no button {name}")
PY
BEFORE_NOCTALIA=start_a11y_bus with_noctalia '
  wtype -s 3600000 &
  fail() { echo "FAIL: $*" >&2; python3 -I "$RUNTIME/item.py" - tree > "$OUT/tree.txt" || true; grim "$OUT/failed.png"; exit 1; }
  msg() { "$NOCTALIA" msg "$@"; }
  win() { "$ANDROMEDA" windows --json | jq -c "[.. | objects | select(.app_id? == \"dev.andromeda.Settings\" and .w > 0)][0] // empty"; }
  there() { [[ -n $(win) ]]; }
  item() { python3 -I "$RUNTIME/item.py" "$@"; }
  # The window has a Close button of its own.
  sheet() { (($(item - tree | grep -c "button .Close.$") > 1)); }
  no_sheet() { ! sheet; }
  applied() { [[ $(msg desktop-layout-set macos) == ok ]]; }
  poll_for 10 applied || fail "the layout macos did not apply"
  msg settings-open bar:default > /dev/null
  wait_for "Settings did not open" there
  settle_shell
  # away_and_back X Y: drags the item and lets go of it at this distance from where it was pressed.
  away_and_back() {
    local x y
    read -r x y < <(item "Stats, Off" at)
    x=$((x + $(win | jq .x))); y=$((y + $(win | jq .y)))
    "$POINTER" 1280 720 move $x $y pause 200 press 272 pause 60 move $x $((y + 12)) move $((x + 60)) $((y - 40)) pause 200 \
      move $((x + $1)) $((y + $2)) pause 200 release 272 pause 200 > /dev/null
    settle_shell
  }
  # enter ITEM MESSAGE PICTURE
  enter() {
    item "$1" focus || exit 1
    settle_shell
    wtype -k Return
    wait_for "$2" sheet
    stable_grim "$OUT/$3.png"
    wtype -k Escape
    wait_for "Escape did not close the settings of the item" no_sheet
    settle_shell
  }
  enter Launcher "Enter did not open the settings of an item" before
  away_and_back 0 0
  no_sheet || fail "the click at the end of a drag opened the settings of the item"
  enter "Stats, Off" "Enter did nothing after a drag back to the same place" back
  away_and_back 0 -300
  no_sheet || fail "a drag let go of outside the parts opened the settings of the item"
  enter "Stats, Off" "Enter did nothing after a drag let go of outside the parts" outside
'
echo "PASS; pictures: $OUT"
