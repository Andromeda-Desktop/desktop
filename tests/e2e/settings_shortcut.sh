#!/usr/bin/env bash
# The shell must be the real binary in the compositor's configured bindir.
# For an isolated source build use -Dbindir="$PWD/build/subprojects/shell" in
# compositor's Meson setup and -Dtest_ipc=enabled. Test clients can't summon.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/settings-shortcut}
source "$(dirname "$0")/lib.sh"
if [[ -e $ROOT/compositor/build-debug/andromeda_data_dir.h ]] &&
  ! grep -Fq "\"$(dirname "$(realpath "$NOCTALIA")")\"" "$ROOT/compositor/build-debug/andromeda_data_dir.h"; then
  echo 'SKIP: configure compositor bindir to the private shell build directory'
  exit 77
fi
export SHORTCUT_FIXTURE=${1:-current}
case $SHORTCUT_FIXTURE in
  current|explicit) boot_headless 1 ;;
  copied|included|custom|redundant) boot_headless 1 layered ;;
  *) echo "Usage: $0 [current|explicit|copied|included|custom|redundant]" >&2; exit 2 ;;
esac
cat >> "$RUNTIME/andromeda.toml" <<'TOML'
focus_on_activate = false
[layout]
mode = "scrolling"
[[window_rule]]
match.app_id = "^dev.andromeda.Settings$"
default_floating = false
[output.HEADLESS-1]
workspaces = 3
TOML
binding='"Mod+I" = { action = "shell:settings-toggle", repeat = false }'
case $SHORTCUT_FIXTURE in
  current) binding='"Mod+I" = { action = "shell:settings-open", repeat = false }' ;;
  included)
    printf '\n[include]\nfiles = ["shortcuts.toml"]\n' >> "$RUNTIME/andromeda.toml"
    printf '[keybinds]\n%s\n' "$binding" > "$RUNTIME/home/.config/andromeda/shortcuts.toml"
    binding="" ;;
  redundant) binding='"Mod+I" = { action = "shell:settings-toggle", repeat = false, allow_when_locked = false }' ;;
  custom) binding='"Mod+I" = { action = "shell:settings-toggle", repeat = false, cooldown_ms = 30 }' ;;
esac
[[ -z $binding ]] || printf '\n[keybinds]\n%s\n' "$binding" >> "$RUNTIME/andromeda.toml"
run "$ANDROMEDA" msg config-reload > /dev/null

with_noctalia '
  fail() { echo "FAIL: $*" >&2; "$ANDROMEDA" windows --json >&2; "$ANDROMEDA" workspaces --json >&2; exit 1; }
  settings() { "$ANDROMEDA" windows --json | jq -c "[.[] | select(.app_id == \"dev.andromeda.Settings\")]"; }
  workspace() { "$ANDROMEDA" workspaces --json | jq -r ".[] | select(.active) | .id"; }
  opened() { settings | jq -e "length == 1 and .[0].visible" > /dev/null; }
  presented() { settings | jq -e --arg id "$id" --arg ws "$ws2" "length == 1 and .[0].id == \$id and .[0].workspace == \$ws and .[0].active and .[0].visible" > /dev/null; }
  unchanged() {
    [[ $(workspace) == "$ws2" ]] &&
      settings | jq -e --arg id "$id" --arg ws "$ws1" "length == 1 and .[0].id == \$id and .[0].workspace == \$ws and (.[0].visible | not)" > /dev/null
  }
  shortcut() {
    "$ANDROMEDA" seat-key-test press 125
    "$ANDROMEDA" seat-key-test tap 23
    "$ANDROMEDA" seat-key-test release 125
    settle_shell
    settle_shell
  }
  "$NOCTALIA" msg settings-open about > /dev/null
  poll_for 5 opened || fail "Settings not open"
  settle_shell
  id=$(settings | jq -er ".[0].id | select(length > 0)")
  tiled() { settings | jq -e ".[0].floating == false" > /dev/null; }
  tiled || fail "Settings fixture must start tiled"
  ws1=$(workspace)
  "$ANDROMEDA" msg workspace-next > /dev/null
  settle_shell
  ws2=$(workspace)
  [[ -n $ws2 && $ws1 != "$ws2" ]] || fail "no second workspace"
  unchanged || fail "fixture did not hide original Settings"
  "$ANDROMEDA" msg shell:settings-open > /dev/null
  settle_shell
  settle_shell
  unchanged || fail "program action caused a move or activation"
  if [[ $SHORTCUT_FIXTURE == included || $SHORTCUT_FIXTURE == custom || $SHORTCUT_FIXTURE == explicit || $SHORTCUT_FIXTURE == redundant ]]; then
    shortcut
    unchanged || fail "settings summon changed an intentional toggle"
    "$ANDROMEDA" msg workspace-previous > /dev/null
    focused() { settings | jq -e "length == 1 and .[0].active" > /dev/null; }
    poll_for 5 focused || fail "could not refocus the original Settings window"
    shortcut
    settings | jq -e "length == 0" > /dev/null || fail "intentional toggle was swallowed"
    echo "PASS: preserved intentionally configured Settings toggle ($SHORTCUT_FIXTURE)"
    exit 0
  fi
  if [[ $SHORTCUT_FIXTURE == copied ]]; then
    grep -Fq "Mod+I = '\''shell:settings-toggle'\''" "$OUT/andromeda.log" ||
      fail "copied settings shortcut was not migrated"
  fi
  # Observe the compositor events too: checking just the last active workspace could
  # miss a switch to the source followed by an immediate switch back.
  events="$RUNTIME/settings-workspaces.jsonl"
  "$ANDROMEDA" subscribe workspaces > "$events" &
  observer=$!
  poll_for 5 test -s "$events" || fail "no initial workspace event"
  shortcut
  poll_for 5 presented || fail "simulated seat Mod+I did not summon the same root"
  tiled || fail "summon changed placement"
  [[ $(workspace) == "$ws2" ]] || fail "summon finished on the wrong workspace"
  focused_event() {
    jq -se --arg id "$id" --arg ws "$ws2" \
      "any(.[] | select(.event == \"workspaces\") | .data[]; .active and .id == \$ws and .focused_window == \$id)" \
      "$events" > /dev/null
  }
  poll_for 5 focused_event || fail "no focus event for the moved root"
  kill "$observer"
  wait "$observer" || :
  jq -se --arg ws "$ws2" "all(.[] | select(.event == \"workspaces\") | .data[] | select(.active); .id == \$ws)" \
    "$events" > /dev/null || fail "summon published a switch to another workspace"
  shortcut
  presented && [[ $(workspace) == "$ws2" ]] || fail "a second press toggled or replaced the window"

  ws1=$ws2
  "$ANDROMEDA" msg workspace-next > /dev/null
  settle_shell
  ws2=$(workspace)
  unchanged || fail "could not hide the same window a second time"
  "$ANDROMEDA" msg workspace-set-layout:floating > /dev/null
  settle_shell
  "$ANDROMEDA" workspaces --json | jq -e ".[] | select(.active and .layout == \"floating\")" > /dev/null
  shortcut
  unchanged && tiled || fail "summon would have floated a tile on another layout"
  "$ANDROMEDA" msg workspace-set-layout:scrolling > /dev/null
  settle_shell
  printf "\n[[window_rule]]\nmatch.app_id = \"^dev.andromeda.Settings$\"\nfocus_on_activate = false\n" >> "$RUNTIME/andromeda.toml"
  "$ANDROMEDA" msg config-reload > /dev/null
  settle_shell
  shortcut
  unchanged || fail "explicit focus denial was overruled"
  echo "PASS: $id, Mod+I summon, repeat, IPC and focus-rule negatives"
'
