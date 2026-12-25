#!/usr/bin/env bash
# The progress an app reports for its icon (com.canonical.Unity.LauncherEntry, docs/design/rulebook/09a) shows under that
# icon in the taskbar and in the dock. Fails when:
#   - a reported progress does not draw under the icon, or draws under the wrong one,
#   - anything else in the row moves for it,
#   - it stays after the app has left the bus without a last word.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/icon-progress}
source "$(dirname "$0")/lib.sh"
H=$RUNTIME/home
boot_headless 1
mkdir -p "$H/.local/share/applications"
for app in one two; do
  printf '[Desktop Entry]\nType=Application\nName=App %s\nExec=true\nIcon=text-x-generic\n' "$app" \
    > "$H/.local/share/applications/e2e.$app.desktop"
done
cat > "$OUT/report.py" <<'PY'
"""Reports a progress for an app, like a browser with a download, and stays on the bus until it is killed."""
import sys

from gi.repository import Gio, GLib

bus = Gio.bus_get_sync(Gio.BusType.SESSION)
props = {"progress": GLib.Variant("d", float(sys.argv[2])), "progress-visible": GLib.Variant("b", True)}
bus.emit_signal(None, "/e2e", "com.canonical.Unity.LauncherEntry", "Update",
                GLib.Variant("(sa{sv})", (f"application://{sys.argv[1]}.desktop", props)))
GLib.MainLoop().run()
PY
cat >> "$H/.config/andromeda/shell/config.toml" <<'CONFIG'

[bar.default]
position = "top"
islands = false
start = ["windows_taskbar"]
center = []
end = []
thickness = 48
margin_ends = 0
margin_edge = 0
padding = 12

[widget.windows_taskbar]
pinned = ["e2e.one", "e2e.two"]

[dock]
enabled = true
hide = "never"
pinned = ["e2e.one", "e2e.two"]
[weather]
enabled = false
CONFIG

export DESK_DOCK_GEOMETRY=1 ANDROMEDA_LOG_LEVEL=debug
with_noctalia '
  fail() { echo "FAIL: $*"; exit 1; }
  item() { grep "dock item e2e.$1 " "$OUT/noctalia.log" | tail -n 1 | awk "{print \$(NF-3), \$(NF-2), \$(NF-1), \$NF}"; }
  has_dock() { [[ -n $(item one) && -n $(item two) ]]; }
  WAIT_S=10 wait_for "the dock did not show both apps" has_dock
  settle_shell
  layer=$("$ANDROMEDA" layers --json | jq -r "[.[] | select(.namespace == \"andromeda-dock\")][0] | \"\(.x) \(.y)\"")
  read -r lx ly <<< "$layer"
  # A box of the screen from a dock item: the row under its icon, 8 high.
  under() { read -r x y w h <<< "$(item "$1")"; echo "$((lx + x)),$((ly + y + h)) ${w}x8"; }
  bar_one="12,4 40x40"
  bar_two="56,4 40x40"
  shot() { stable_grim -g "$bar_one" "$OUT/$1-bar-one.png"; stable_grim -g "$bar_two" "$OUT/$1-bar-two.png"
    stable_grim -g "$(under one)" "$OUT/$1-dock-one.png"; stable_grim -g "$(under two)" "$OUT/$1-dock-two.png"
    stable_grim "$OUT/$1.png"; }
  same() { cmp -s "$OUT/$1.png" "$OUT/$2.png"; }
  shot idle

  python3 "$OUT/report.py" e2e.one 0.6 &
  sender=$!
  marked() { stable_grim -g "$bar_one" "$OUT/try.png"; ! same idle-bar-one try; }
  poll_for 5 marked || fail "the taskbar shows no progress"
  settle_shell
  shot marked
  same idle-dock-one marked-dock-one && fail "the dock shows no progress"
  same idle-bar-two marked-bar-two || fail "the other app in the taskbar changed"
  same idle-dock-two marked-dock-two || fail "the other app in the dock changed"

  kill "$sender"
  gone() { stable_grim -g "$bar_one" "$OUT/try.png"; same idle-bar-one try; }
  poll_for 5 gone || fail "the progress stayed after its app left"
  settle_shell
  shot after
  same idle-dock-one after-dock-one || fail "the progress stayed in the dock"
'
echo "ok icon_progress"
