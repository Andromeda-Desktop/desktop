#!/usr/bin/env bash
# Singletons survive repeat opens and toggles from another workspace. Plain IPC must not
# move, activate or destroy the old surface, even when XDG activation is permissive.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/utility-window-intent}
if [[ $# == 0 ]]; then
  for policy in default global rule; do
    OUT="$OUT/$policy" bash "$0" "$policy"
  done
  exit 0
fi
export UTILITY_TEST_APP=${2:-all}
case "$UTILITY_TEST_APP" in
  all|settings|wallpaper|activity) ;;
  *) echo "Usage: $0 [default|global|rule [settings|wallpaper|activity]]" >&2; exit 2 ;;
esac
source "$(dirname "$0")/lib.sh"
boot_headless 1
case "$1" in
  default) ;;
  global)
    run "$ANDROMEDA" config set general.focus_on_activate true > /dev/null
    [[ $(run "$ANDROMEDA" config get general.focus_on_activate) == true ]]
    ;;
  rule)
    [[ $(run "$ANDROMEDA" config get general.focus_on_activate) == false ]]
    cat >> "$RUNTIME/andromeda.toml" <<'TOML'

[[window_rule]]
match.app_id = "^(dev[.]andromeda[.]Settings|dev[.]andromeda[.]Wallpaper|dev[.]andromeda[.]Activity)$"
focus_on_activate = true
TOML
    run "$ANDROMEDA" msg config-reload > /dev/null
    ;;
  *) echo "Usage: $0 [default|global|rule [settings|wallpaper|activity]]" >&2; exit 2 ;;
esac
echo "Test focus policy: $1"
case "$UTILITY_TEST_APP" in
  all|wallpaper) install_wallpaper_app ;;
esac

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

  exercise() {
    app=$1
    local open=$2 toggle=$3 close=$4 id ws1 ws2 repeat events observer
    send "$open"
    WAIT_S=10 wait_for "$app did not open" mapped
    id=$(window | jq -r ".[0].id")
    [[ -n $id && $id != null ]] || fail "$app has no compositor id"
    ws1=$(active_ws)
    [[ $(window | jq -r ".[0].workspace") == "$ws1" ]] || fail "$app was not opened here"
    "$ANDROMEDA" msg workspace-next > /dev/null
    settle_shell
    ws2=$(active_ws)
    [[ -n $ws2 && $ws2 != "$ws1" ]] || fail "fixture failed to switch workspaces"
    WAIT_S=5 wait_for "$app did not become hidden" hidden
    events="$OUT/$app-workspaces.jsonl"
    "$ANDROMEDA" subscribe workspaces > "$events" &
    observer=$!
    observed_ws() {
      jq -se --arg ws "$ws2" "any(.[] | select(.event == \"workspaces\") | .data[]; .active and .id == \$ws)" \
        "$events" > /dev/null
    }
    WAIT_S=5 wait_for "no initial workspace event" observed_ws
    for repeat in "$open" "$toggle" "$open"; do
      send "$repeat"
      # Settling twice lets the asynchronous Wayland activation callback flush and
      # the compositor process its request. Check identity, not process count.
      settle_wallpaper
      mapped || fail "$repeat destroyed or duplicated $app"
      [[ $(window | jq -r ".[0].id") == "$id" ]] || fail "$repeat replaced $app"
      [[ $(active_ws) == "$ws2" ]] || fail "$repeat stole the workspace"
      [[ $(window | jq -r ".[0].workspace") == "$ws1" ]] || fail "$repeat moved $app without input"
      hidden || fail "$repeat revealed $app without input"
    done
    kill "$observer"
    wait "$observer" || :
    jq -se --arg ws "$ws2" "all(.[] | select(.event == \"workspaces\") | .data[] | select(.active); .id == \$ws)" \
      "$events" > /dev/null || fail "$app published a switch to another workspace"
    "$ANDROMEDA" msg "window-focus:$id" > /dev/null
    WAIT_S=5 wait_for "explicit window selection did not focus $app" focused
    [[ $(active_ws) == "$ws1" ]] || fail "explicit selection did not return to $app"
    if [[ $open != "$toggle" ]]; then
      send "$open"
      settle_wallpaper
      [[ $(window | jq -r ".[0].id") == "$id" ]] || fail "opening a focused $app closed it"
    fi
    if [[ -n $close ]]; then
      send "$close"
    else
      "$ANDROMEDA" msg "window-close:$id" > /dev/null
    fi
    WAIT_S=5 wait_for "$app did not close" closed
    WAIT_S=5 wait_for "the Wallpaper app did not exit" wallpaper_exited
  }

  case "$UTILITY_TEST_APP" in
    all|settings) exercise dev.andromeda.Settings "settings-open about" "settings-toggle" "settings-toggle" ;;
  esac
  case "$UTILITY_TEST_APP" in
    all|wallpaper) exercise dev.andromeda.Wallpaper "panel-open wallpaper" "panel-toggle wallpaper" "panel-toggle wallpaper" ;;
  esac
  case "$UTILITY_TEST_APP" in
    # Activity has no IPC toggle or close.
    all|activity) exercise dev.andromeda.Activity "activity-open" "activity-open" "" ;;
  esac
'
echo PASS
