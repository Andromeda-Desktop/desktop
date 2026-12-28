#!/usr/bin/env bash
# A simulated seat keyboard runs the configured Wallpaper shortcut through the real compositor and session shell.
# Set compositor bindir to the private shell build directory and enable test IPC, as for settings_shortcut.sh.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/wallpaper-shortcut}
source "$(dirname "$0")/lib.sh"
if [[ -e $ROOT/compositor/build-debug/andromeda_data_dir.h ]] &&
  ! grep -Fq "\"$(dirname "$(realpath "$NOCTALIA")")\"" "$ROOT/compositor/build-debug/andromeda_data_dir.h"; then
  echo "SKIP: configure compositor bindir to the private shell build directory"
  exit 77
fi
boot_headless 1
install_wallpaper_app
cat >> "$RUNTIME/andromeda.toml" <<'TOML'
focus_on_activate = true
[layout]
mode = "scrolling"
[[window_rule]]
match.app_id = "^dev.andromeda.Wallpaper$"
default_floating = false
[output.HEADLESS-1]
workspaces = 3
[keybinds]
"Ctrl+Shift+F11" = { action = "shell:panel-open wallpaper", repeat = false }
TOML
run "$ANDROMEDA" msg config-reload > /dev/null
export POINTER=$ROOT/compositor/build-debug/tests/pointer-client

with_noctalia '
  fail() { echo "FAIL: $*" >&2; "$ANDROMEDA" windows --json >&2; "$ANDROMEDA" workspaces --json >&2; exit 1; }
  app() { "$ANDROMEDA" windows --json | jq -c --arg app "$1" "[.[] | select(.app_id == \$app)]"; }
  picker() { app dev.andromeda.Wallpaper; }
  workspace() { "$ANDROMEDA" workspaces --json | jq -er ".[] | select(.active) | .id"; }
  active() { picker | jq -e "length == 1 and .[0].visible and .[0].active" > /dev/null; }
  preserved() {
    picker | jq -e --arg id "$id" --arg ws "$1"       "length == 1 and .[0].id == \$id and .[0].workspace == \$ws and (.[0].floating | not)" > /dev/null
  }
  hidden() {
    [[ $(workspace) != "$1" ]] && preserved "$1" && picker | jq -e ".[0].visible | not" > /dev/null
  }
  shortcut() {
    "$ANDROMEDA" seat-key-test press 29
    "$ANDROMEDA" seat-key-test press 42
    "$ANDROMEDA" seat-key-test tap 87
    "$ANDROMEDA" seat-key-test release 42
    "$ANDROMEDA" seat-key-test release 29
    settle_wallpaper
  }
  next_workspace() {
    "$ANDROMEDA" msg workspace-next > /dev/null
    settle_shell
  }

  "$NOCTALIA" msg settings-open about > /dev/null
  settings_mapped() { app dev.andromeda.Settings | jq -e "length == 1 and .[0].visible" > /dev/null; }
  poll_for 5 settings_mapped || fail "Settings did not map"
  sid=$(app dev.andromeda.Settings | jq -er ".[0].id | select(length > 0)")
  shortcut
  poll_for 10 active || fail "shortcut did not cold-open Wallpaper"
  id=$(picker | jq -er ".[0].id | select(length > 0)")
  ws1=$(workspace)
  preserved "$ws1" || fail "Wallpaper fixture did not start tiled"

  next_workspace
  ws2=$(workspace)
  hidden "$ws1" || fail "fixture did not hide Wallpaper"
  "$NOCTALIA" msg panel-open wallpaper > /dev/null
  "$NOCTALIA" msg panel-toggle wallpaper > /dev/null
  "$ANDROMEDA" msg "shell:panel-open wallpaper" > /dev/null
  "$POINTER" 1280 720 keyboard-only mod control+shift tap 87 mod none > /dev/null
  settle_wallpaper
  hidden "$ws1" && [[ $(workspace) == "$ws2" ]] || fail "IPC or virtual keyboard moved or closed Wallpaper"

  events="$OUT/workspaces.jsonl"
  "$ANDROMEDA" subscribe workspaces > "$events" &
  observer=$!
  poll_for 5 test -s "$events" || fail "no initial workspace event"
  shortcut
  poll_for 5 active && preserved "$ws2" || fail "seat shortcut did not move the existing Wallpaper picker"
  app dev.andromeda.Settings | jq -e --arg id "$sid" --arg ws "$ws1"     "length == 1 and .[0].id == \$id and .[0].workspace == \$ws and (.[0].visible | not)" > /dev/null     || fail "Wallpaper shortcut affected Settings"
  focus_event() {
    jq -se --arg id "$id" --arg ws "$ws2"       "any(.[] | select(.event == \"workspaces\") | .data[]; .active and .id == \$ws and .focused_window == \$id)"       "$events" > /dev/null
  }
  poll_for 5 focus_event || fail "the existing picker was not focused on the destination"
  kill "$observer"
  wait "$observer" || :
  jq -se --arg ws "$ws2" "all(.[] | select(.event == \"workspaces\") | .data[] | select(.active); .id == \$ws)"     "$events" > /dev/null || fail "Wallpaper summon published a switch to the source workspace"

  shortcut
  active && preserved "$ws2" || fail "repeat shortcut closed or replaced the picker"
  next_workspace
  ws3=$(workspace)
  hidden "$ws2" || fail "fixture did not hide Wallpaper again"
  "$ANDROMEDA" msg workspace-set-layout:floating > /dev/null
  settle_shell
  "$ANDROMEDA" workspaces --json | jq -e ".[] | select(.active and .layout == \"floating\")" > /dev/null
  shortcut
  hidden "$ws2" && [[ $(workspace) == "$ws3" ]] || fail "shortcut changed Wallpaper placement across layouts"

  "$ANDROMEDA" msg "window-close:$id" > /dev/null
  closed() { picker | jq -e "length == 0" > /dev/null; }
  poll_for 5 closed || fail "Wallpaper did not close"
  poll_for 5 wallpaper_exited || fail "the closed Wallpaper app did not exit"
  shortcut
  poll_for 10 active || fail "shortcut did not open a fresh picker after unmap"
  [[ $(picker | jq -r ".[0].id") != "$id" ]] || fail "fresh picker reused the old window"
  echo "PASS: Wallpaper seat shortcut cold and warm, no source hop, independent Settings root, IPC/virtual/layout negatives, repeat and fresh reopen"
'
