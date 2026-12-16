#!/usr/bin/env bash
# Singletons survive repeat opens and toggles from another workspace. Plain IPC carries
# no input serial: it must not steal focus, move a window, or destroy its old surface.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/utility-window-intent}
source "$(dirname "$0")/lib.sh"
boot_headless 1

with_noctalia '
  fail() { echo "FAIL: $*" >&2; exit 1; }

  send() {
    local -a words
    read -ra words <<< "$1"
    "$NOCTALIA" msg "${words[@]}" > /dev/null
  }
  window() {
    "$ANDROMEDA" windows --json | jq -c --arg app "$app" "[.[] | select(.app_id == \$app)]"
  }
  mapped() { [[ $(window | jq length) == 1 ]]; }
  closed() { [[ $(window | jq length) == 0 ]]; }
  focused() { window | jq -e "length == 1 and .[0].active" > /dev/null; }
  active_ws() { "$ANDROMEDA" workspaces --json | jq -r ".[] | select(.active) | .id"; }
  hidden() { window | jq -e "length == 1 and (.[0].visible | not)" > /dev/null; }
  attention_requested() { window | jq -e "length == 1 and .[0].urgent" > /dev/null; }

  exercise() {
    app=$1
    local open=$2 toggle=$3 close=$4 id ws1 ws2 repeat
    send "$open"
    WAIT_S=5 wait_for "$app did not open" mapped
    id=$(window | jq -r ".[0].id")
    [[ -n $id && $id != null ]] || fail "$app has no compositor id"
    ws1=$(active_ws)
    [[ $(window | jq -r ".[0].workspace") == "$ws1" ]] || fail "$app was not opened here"
    "$ANDROMEDA" msg workspace-next > /dev/null
    settle_shell
    ws2=$(active_ws)
    [[ -n $ws2 && $ws2 != "$ws1" ]] || fail "fixture failed to switch workspaces"
    WAIT_S=5 wait_for "$app did not become hidden" hidden
    for repeat in "$open" "$toggle" "$open"; do
      send "$repeat"
      # Settling twice lets the asynchronous Wayland activation callback flush and
      # the compositor process its request. Check identity, not process count.
      settle_shell
      settle_shell
      mapped || fail "$repeat destroyed or duplicated $app"
      WAIT_S=5 wait_for "$repeat did not request attention for $app" attention_requested
      [[ $(window | jq -r ".[0].id") == "$id" ]] || fail "$repeat replaced $app"
      [[ $(active_ws) == "$ws2" ]] || fail "$repeat stole the workspace"
      [[ $(window | jq -r ".[0].workspace") == "$ws1" ]] || fail "$repeat moved $app without input"
    done
    "$ANDROMEDA" msg "window-focus:$id" > /dev/null
    WAIT_S=5 wait_for "explicit window selection did not focus $app" focused
    [[ $(active_ws) == "$ws1" ]] || fail "explicit selection did not return to $app"
    if [[ $open != "$toggle" ]]; then
      send "$open"
      settle_shell
      [[ $(window | jq -r ".[0].id") == "$id" ]] || fail "opening a focused $app closed it"
    fi
    send "$close"
    WAIT_S=5 wait_for "$app did not close" closed
  }

  exercise dev.noctalia.Noctalia "settings-open about" "settings-toggle" "settings-toggle"
  exercise dev.andromeda.Wallpaper "panel-open wallpaper" "panel-toggle wallpaper" "panel-toggle wallpaper"
  # Activity shares the same activation path, but has no IPC toggle.
  app=dev.andromeda.Activity
  "$NOCTALIA" msg activity-open > /dev/null
  WAIT_S=5 wait_for "Activity did not open" mapped
  id=$(window | jq -r ".[0].id")
  "$ANDROMEDA" msg workspace-next > /dev/null
  WAIT_S=5 wait_for "Activity did not become hidden" hidden
  ws2=$(active_ws)
  "$NOCTALIA" msg activity-open > /dev/null
  settle_shell
  settle_shell
  WAIT_S=5 wait_for "Activity open did not request attention" attention_requested
  [[ $(window | jq -r ".[0].id") == "$id" && $(active_ws) == "$ws2" ]] || fail "Activity open replaced the window or stole the workspace"
'
echo PASS
