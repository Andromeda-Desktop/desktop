#!/usr/bin/env bash
# A real click or key press on an entry for an open utility window brings it forward from another workspace:
# the Control Center settings button (pointer), a launcher pick of Wallpaper and the desktop menu's Change Wallpaper
# (keyboard). A plain IPC open leaves the window where it is (utility_window_intent.sh).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/utility-window-click}
source "$(dirname "$0")/lib.sh"
export POINTER=$ROOT/compositor/build-debug/tests/pointer-client ANDROMEDA_LOG_LEVEL=debug
boot_headless 1
install_wallpaper_app
printf '\n[accessibility]\nui_scale = 1.0\n' >> "$RUNTIME/home/.config/andromeda/shell/config.toml"
printf '\n[desktop_icons]\nenabled = true\n' >> "$RUNTIME/home/.config/andromeda/shell/config.toml"
run "$ANDROMEDA" log-level debug > /dev/null

with_noctalia '
  fail() { echo "FAIL: $*" >&2; exit 1; }
  window() { "$ANDROMEDA" windows --json | jq -c --arg app "$app" "[.[] | select(.app_id == \$app)]"; }
  mapped() { [[ $(window | jq length) == 1 ]]; }
  closed() { [[ $(window | jq length) == 0 ]]; }
  hidden() { window | jq -e "length == 1 and (.[0].visible | not)" > /dev/null; }
  forward() { window | jq -e "length == 1 and .[0].visible and .[0].active" > /dev/null; }
  active_ws() { "$ANDROMEDA" workspaces --json | jq -r ".[] | select(.active) | .id"; }
  panel_is() { [[ $("$NOCTALIA" msg panel-state) == "$1" ]]; }

  # hide OPEN-COMMAND: open $app, then leave its workspace so it is hidden.
  hide() {
    "$NOCTALIA" msg $1 > /dev/null
    WAIT_S=10 wait_for "$app did not open" mapped
    ws1=$(active_ws)
    "$ANDROMEDA" msg workspace-next > /dev/null
    settle_shell
    [[ $(active_ws) != "$ws1" ]] || fail "fixture failed to switch workspaces"
    WAIT_S=5 wait_for "$app did not become hidden" hidden
    id=$(window | jq -r ".[0].id")
    before=$(wc -l < "$OUT/andromeda.log")
  }
  # raised NAME: the window came forward on its own workspace, once, through an input-backed activation.
  raised() {
    WAIT_S=5 wait_for "$1 did not bring $app forward" forward
    [[ $(active_ws) == "$ws1" ]] || fail "$1 did not switch to the $app workspace"
    [[ $(window | jq length) == 1 && $(window | jq -r ".[0].id") == "$id" ]] || fail "$1 replaced $app"
    tail -n +"$((before + 1))" "$OUT/andromeda.log" | grep "xdg-activation policy target_app_id=.$app" > "$OUT/policy.txt" \
      || fail "the compositor saw no activation for $app"
    grep -q "trusted=true.*input_backed=true.*action=focus" "$OUT/policy.txt" || fail "the $1 activation was not input backed"
    echo "PASS: $1 raised $app from another workspace"
    "$ANDROMEDA" msg "window-close:$id" > /dev/null
    WAIT_S=5 wait_for "$app did not close" closed
    WAIT_S=5 wait_for "the Wallpaper app did not exit" wallpaper_exited
  }
  # cc_click DX DY: click the open Control Center sheet at DX from its left edge and DY from its bottom edge.
  cc_click() {
    "$NOCTALIA" msg panel-open control-center quick > /dev/null
    WAIT_S=5 wait_for "no quick page" panel_is "control-center quick"
    sleep 1.3
    read -r px py pw ph other <<< "$("$NOCTALIA" msg panel-rect)"
    "$POINTER" 1280 720 move "$((px + $1))" "$((py + ph + $2))" pause 80 click 272 > /dev/null
  }

  # No geometry query exists for the sheet: the offset comes from a screenshot of the quick page. The settings button
  # is the footer icon second from the right.
  app=dev.andromeda.Settings
  hide "settings-open about"
  cc_click 291 -20
  raised "the Control Center settings button"

  # A launcher pick by keyboard: the launcher closes before the open runs, so the token comes from the pick.
  app=dev.andromeda.Wallpaper
  wtype -s 3600000 &
  hide "panel-open wallpaper"
  "$NOCTALIA" msg panel-open launcher "/pan wallpaper" > /dev/null
  WAIT_S=5 wait_for "the launcher did not open" panel_is launcher
  sleep 0.6
  grim "$OUT/launcher.png"
  wtype -k Return
  raised "the launcher pick"

  # A desktop menu pick by keyboard: the menu closes, and the desktop layer gives up the keyboard, before the action runs.
  hide "panel-open wallpaper"
  area=$("$ANDROMEDA" outputs --json | jq -c ".[0].usable_area")
  "$POINTER" 1280 720 move "$(( $(jq -r ".x + .width" <<< "$area") - 400 ))" "$(( $(jq -r .y <<< "$area") + 300 ))" \
    click 273 > /dev/null
  settle_shell
  sleep 0.4
  grim "$OUT/desktop-menu.png"
  wtype -k End
  wtype -k Up -k Up -k Up
  wtype -k Return
  raised "the desktop menu pick"
'
echo PASS
