#!/usr/bin/env bash
# The same running GTK application exposes its actions beside the title and in the Windows task strip.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/bar-app-menu}
E2E_DIR=$(cd "$(dirname "$0")" && pwd)
export E2E_DIR
source "$E2E_DIR/lib.sh"
boot_headless 1
cat >> "$RUNTIME/home/.config/andromeda/shell/config.toml" <<'CONFIG'

[bar.default]
islands = false
[[bar.default.capsule_group]]
id = "status"
members = ["status_network", "status_volume", "status_battery"]
fill = "#00000000"
radius = 8
hover_as_one = false
[dock]
enabled = false
CONFIG

with_noctalia '
  wtype -s 3600000 &
  start_window() {
    GDK_BACKEND=wayland python3 -I "$E2E_DIR/menu_app.py" "$1" > "$OUT/$1.log" 2>&1 &
    wait_for "$1 did not take focus" focused "$1"
    settle_shell
  }
  focused() { [[ $("$ANDROMEDA" windows --json | jq -r ".[] | select(.active) | .title") == "$1" ]]; }
  open_menu() { [[ $("$NOCTALIA" msg app-menu) == ok ]]; }
  activation() { [[ $(grep -c "^activated new-window$" "$OUT/$1.log" || true) == "$2" ]]; }
  invoke() {
    stable_grim "$OUT/$1-closed.png"
    wait_for "$1: the exported menu did not open" open_menu
    stable_grim "$OUT/$1-open.png"
    wtype -k Right
    stable_grim "$OUT/$1-file.png"
    wtype -k Return
    wait_for "$1: the first File action did not reach $2" activation "$2" "$3"
    wait_for "$1: focus did not return to $2" focused "$2"
  }
  start_window Notes
  invoke classic Notes 1
  set_bar() { [[ $("$NOCTALIA" msg config-set "bar.default.$1" "$2") == ok ]]; }
  set_bar position "\"bottom\""
  set_bar thickness 48
  set_bar margin_ends 0
  set_bar margin_edge 0
  set_bar padding 0
  set_bar widget_spacing 4
  set_bar start "[\"weather\"]"
  set_bar center "[\"start\", \"search_pill\", \"task_view\", \"windows_taskbar\"]"
  set_bar end "[\"tray\", \"island_divider\", \"group:status\", \"control_center_button\", \"island_divider\", \"windows_clock\", \"notifications\", \"show_desktop\"]"
  settle_shell
  invoke windows Notes 2
  start_window Draft
  wait_for "menu did not open for second window" open_menu
  stable_grim "$OUT/windows-draft.png"
  wtype -k Escape
  wait_for "Escape did not restore focus" focused Draft
  invoke grouped Draft 1
  activation Notes 2
'
echo "PASS; artifacts: $OUT"
