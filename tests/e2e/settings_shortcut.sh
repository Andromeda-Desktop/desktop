#!/usr/bin/env bash
# The shell must be the real binary in the compositor's configured bindir.
# For an isolated source build use -Dbindir="$PWD/shell/build-debug" in
# compositor's Meson setup and -Dtest_ipc=enabled. Test clients can't summon.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/settings-shortcut}
source "$(dirname "$0")/lib.sh"
if [[ -e $ROOT/compositor/build-debug/andromeda_data_dir.h ]] &&
  ! grep -Fq "\"$(dirname "$(realpath "$NOCTALIA")")\"" "$ROOT/compositor/build-debug/andromeda_data_dir.h"; then
  echo 'SKIP: configure compositor bindir to the private shell build directory'
  exit 77
fi
boot_headless 1
cat >> "$RUNTIME/andromeda.toml" <<'TOML'
focus_on_activate = false
[output.HEADLESS-1]
workspaces = 3
[keybinds]
"Mod+I" = { action = "shell:settings-open", repeat = false }
TOML
run "$ANDROMEDA" msg config-reload > /dev/null

with_noctalia '
  fail() { echo "FAIL: $*" >&2; "$ANDROMEDA" windows --json >&2; "$ANDROMEDA" workspaces --json >&2; exit 1; }
  settings() { "$ANDROMEDA" windows --json | jq -c "[.[] | select(.app_id == \"dev.noctalia.Noctalia\")]"; }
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
  shortcut
  poll_for 5 presented || fail "physical Mod+I did not summon the same root"
  [[ $(workspace) == "$ws2" ]] || fail "summon visited the old workspace"
  shortcut
  presented && [[ $(workspace) == "$ws2" ]] || fail "a second press toggled or replaced the window"

  ws1=$ws2
  "$ANDROMEDA" msg workspace-next > /dev/null
  settle_shell
  ws2=$(workspace)
  unchanged || fail "could not hide the same window a second time"
  printf "\n[[window_rule]]\nmatch.app_id = \"^dev.noctalia.Noctalia$\"\nfocus_on_activate = false\n" >> "$RUNTIME/andromeda.toml"
  "$ANDROMEDA" msg config-reload > /dev/null
  settle_shell
  shortcut
  unchanged || fail "explicit focus denial was overruled"
  echo "PASS: $id, Mod+I summon, repeat, IPC and focus-rule negatives"
'
