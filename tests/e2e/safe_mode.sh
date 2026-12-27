#!/usr/bin/env bash
# A desktop that keeps crashing opens in safe mode (shell/src/app/safe_mode.h). The script plays systemd: it starts the
# shell again after each end and runs the unit's own ExecStopPost with systemd's words for it.
# U1: the unit counts crashes, and not a kill for memory or a compositor that went away; an end on purpose forgets them.
# S1: two crashes keep the user's desktop; the third opens safe mode with its card, the mark in the bar, no plugin and
#     no saved history read (each is a pipe that would hold a reader for ever).
# S2: a setting that safe mode leaves out cannot be changed there; the others can.
# S3: one press on the card brings the user's desktop back, with every settings file and history as it was.
# S4: crashes while the session is locked: the card waits for the unlock (needs E2E_PASSWORD, the password of the user that
#     runs this, and a PAM service andromeda-lock; left out without them).
# S5: safe mode that crashes twice comes back with the built-in settings.
# S6: settings that stop whoever reads them (a file that never ends) still open safe mode.
# S7: a shell that stays away: the compositor says so, its shortcuts still open a terminal and the log out question.
# LAYOUT (andromeda, macos or windows) picks the desktop, THEME (dark or light) its look. Writes noctalia.log,
# andromeda.log and pictures to $OUT (default ./artifacts/safe-mode).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/safe-mode}
source "$(dirname "$0")/lib.sh"
rm -rf "$OUT"
boot_headless 1
CONFIG=$RUNTIME/home/.config/andromeda/shell
PLUGIN=$RUNTIME/home/.local/share/andromeda/shell/plugins/shopping
mkdir -p "$PLUGIN"
cat > "$PLUGIN/plugin.toml" << 'TOML'
id = "e2e/shopping"
name = "Shopping list"
version = "1.0.0"
plugin_api = 44
author = "E2E"
license = "MIT"
icon = "shopping-cart"
description = "A list for the test."

[[service]]
id = "service"
entry = "service.luau"
TOML
printf 'andromeda.log("the plugin runs")\n' > "$PLUGIN/service.luau"
sed -i '0,/^\[plugins\]$/s//[plugins]\nenabled = ["e2e\/shopping"]/' "$CONFIG/config.toml"
{
  printf '\n[hooks]\nstarted = "touch %s/hook-ran"\n' "$OUT"
  printf '\n[theme]\nmode = "%s"\n' "${THEME:-dark}"
  case ${LAYOUT:-andromeda} in
    macos) printf '\n[bar.main]\nposition = "top"\nislands = false\n' ;;
    windows) printf '\n[bar.main]\nposition = "bottom"\nislands = false\n' ;;
  esac
} >> "$CONFIG/config.toml"
export UNIT=$ROOT/session/andromeda-shell.service

with_noctalia '
  fail() { echo "FAIL: $*" >&2; exit 1; }
  WAIT_S=20
  CRASHES=$XDG_RUNTIME_DIR/andromeda-shell-crashes
  STATE=$XDG_RUNTIME_DIR/andromeda-safe-mode
  after_stop=$(sed -n "s/^ExecStopPost=\/bin\/sh -c '\''\(.*\)'\''\$/\1/p" "$UNIT")
  [[ -n $after_stop ]] || fail "the unit has no ExecStopPost"
  stopped() { SERVICE_RESULT=$1 EXIT_STATUS=$2 /bin/sh -c "$after_stop"; }
  crashes() { if [[ -e $CRASHES ]]; then wc -l < "$CRASHES"; else echo 0; fi; }
  expect_crashes() { [[ $(crashes) == "$1" ]] || fail "$2: $(crashes) crashes, not $1"; }

  stopped signal SEGV; stopped core-dump ABRT; stopped exit-code 1; stopped watchdog ABRT; expect_crashes 4 "U1: crashes"
  stopped oom-kill KILL; stopped success 75; stopped timeout TERM; expect_crashes 4 "U1: no crash"
  echo "safe 1.00" > "$STATE"
  stopped success 75; [[ -e $STATE ]] || fail "U1: a compositor restart ended safe mode"
  stopped success TERM; expect_crashes 0 "U1: a log out"
  [[ ! -e $STATE ]] || fail "U1: a log out keeps safe mode"
  echo "U1 pass: the unit counts crashes only"

  # Every file of the user that a safe mode may not change.
  files() { (cd "$HOME" && find .config/andromeda .local/state/andromeda .local/share/andromeda -type f -print0 2> /dev/null | sort -z | xargs -0 sha256sum); }
  # As andromeda-shell.service: again after every end but a clean one, and ExecStopPost before the next start.
  unit() {
    while [[ ! -e $OUT/stop ]]; do
      echo "--- start" >> "$OUT/noctalia.log"
      "$NOCTALIA" >> "$OUT/noctalia.log" 2>&1 &
      echo $! > "$OUT/shell.pid"
      code=0; wait $! || code=$?
      case $code in
        0) stopped success 0 ;;
        75) stopped success 75 ;;
        *) if ((code > 128)); then stopped signal "$code"; else stopped exit-code "$code"; fi ;;
      esac
      [[ ! -e $OUT/between ]] || . "$OUT/between"
      while [[ -e $OUT/hold ]]; do sleep 0.1; done
      sleep 0.1
    done
  }
  bar_up() { "$ANDROMEDA" layers --json | jq -e "[.. | objects | select((.namespace? // \"\") | startswith(\"andromeda-bar\")) | select(.mapped == true)] | length > 0" > /dev/null; }
  card_up() { "$ANDROMEDA" layers --json | jq -e "[.. | objects | select(.namespace? == \"andromeda-panel\" and .mapped == true)] | length > 0" > /dev/null; }
  no_card() { ! card_up; }
  new_shell() { [[ $(cat "$OUT/shell.pid") != "$1" ]]; }
  ready() { "$NOCTALIA" msg status > /dev/null 2>&1 && bar_up; }
  crash() { local pid; pid=$(cat "$OUT/shell.pid"); kill -SEGV "$pid"; wait_for "$1: no new shell" new_shell "$pid"; wait_for "$1: the new shell is not up" ready; }
  this_start() { tac "$OUT/noctalia.log" | sed "/^--- start/q"; }
  is_safe() { [[ $(this_start) == *"safe mode: the shell crashed"* ]]; }
  is_bare() { [[ $(this_start) == *"safe mode, with the built-in settings"* ]]; }
  key() { wtype "$@"; settle_shell; }

  wtype -s 3600000 & # a keyboard before any surface maps, or none gets the keys
  first=$(jobs -p | head -n 1)
  kill -TERM "$first" 2> /dev/null; wait "$first" 2> /dev/null || true
  rm -f "$OUT/hook-ran"
  unit &
  unit_pid=$!
  wait_for "the shell is not up" test -s "$OUT/shell.pid"
  wait_for "the shell is not up" ready
  wait_for "the hook does not run in a normal start" test -e "$OUT/hook-ran"
  wait_for "the plugin does not run in a normal start" grep -q "the plugin runs" "$OUT/noctalia.log"
  settle_shell; stable_grim "$OUT/before.png"

  crash "S1, first crash"; ! is_safe || fail "S1: safe mode after one crash"
  crash "S1, second crash"; ! is_safe || fail "S1: safe mode after two crashes"
  # Between the third crash and the next start: what the user has, then a pipe in the place of each history.
  cat > "$OUT/between" << SH
rm -f "$OUT/between" "$OUT/hook-ran"
files > "$OUT/files.before"
cp -a "$HOME/.local/state/andromeda" "$OUT/histories"
find "$HOME/.local/state/andromeda" -type f ! -name overrides.toml ! -name .setup-complete ! -path "*/crashes/*" ! -path "*/running/*" | while read -r f; do rm "\$f"; mkfifo "\$f"; done
SH
  crash "S1, third crash"
  is_safe || fail "S1: no safe mode after the third crash"
  wait_for "S1: the card does not open" card_up
  settle_shell; stable_grim "$OUT/card.png"
  [[ ! -e $OUT/hook-ran ]] || fail "S1: the own command of the user ran"
  ! [[ $(this_start) == *"the plugin runs"* ]] || fail "S1: the plugin loaded"
  echo "S1 pass: the third crash opens safe mode, and its card says so"

  key -k Escape
  wait_for "S1: Escape does not close the card" no_card
  settle_shell; stable_grim "$OUT/mark.png"
  "$NOCTALIA" msg panel-open safe-mode off > /dev/null
  wait_for "S1: the card does not open again" card_up
  settle_shell; stable_grim "$OUT/off.png"

  "$NOCTALIA" msg config-set bar.main.position \"left\" > "$OUT/refused" 2>&1 && fail "S2: a part that is off could be changed: $(cat "$OUT/refused")"
  echo "S2 pass: $(cat "$OUT/refused")"

  [[ -z $(find "$HOME/.local/state/andromeda" -type f ! -name overrides.toml ! -name .setup-complete ! -path "*/crashes/*" ! -path "*/running/*") ]] ||
    fail "S3: safe mode wrote a history: $(find "$HOME/.local/state/andromeda" -type f)"
  for f in overrides.toml .setup-complete; do
    cmp <(cat "$OUT/histories/shell/$f" 2> /dev/null) <(cat "$HOME/.local/state/andromeda/shell/$f" 2> /dev/null) || fail "S3: safe mode changed $f"
  done
  rm -rf "$HOME/.local/state/andromeda"; mv "$OUT/histories" "$HOME/.local/state/andromeda"
  files > "$OUT/files.after"
  cmp "$OUT/files.before" "$OUT/files.after" || fail "S3: safe mode changed files of the user: $(diff "$OUT/files.before" "$OUT/files.after")"
  "$NOCTALIA" msg panel-close > /dev/null; wait_for "S3: the card stays" no_card
  "$NOCTALIA" msg panel-open safe-mode > /dev/null; wait_for "S3: the card does not open" card_up; settle_shell
  pid=$(cat "$OUT/shell.pid")
  wtype -k Return
  wait_for "S3: Try normal again does not start the shell again" new_shell "$pid"
  wait_for "S3: the shell is not up" ready
  ! [[ $(this_start) == *"safe mode"* ]] || fail "S3: still in safe mode"
  expect_crashes 0 "S3"
  wait_for "S3: the hook does not run again" test -e "$OUT/hook-ran"
  sleep 1; no_card || fail "S3: a card opens in the normal desktop"
  settle_shell; stable_grim "$OUT/after.png"
  echo "S3 pass: one press brings the desktop back, and nothing of the user changed"

  if [[ -n ${E2E_PASSWORD:-} && -r /etc/pam.d/andromeda-lock ]]; then
    "$NOCTALIA" lock > "$OUT/lock.log" 2>&1 &
    lock_pid=$!
    served() { busctl --user status org.andromeda.Lock1 > /dev/null 2>&1; }
    is_locked() { [[ $("$NOCTALIA" msg status 2> /dev/null) == *"\"locked\": true"* ]]; }
    is_open() { [[ $("$NOCTALIA" msg status 2> /dev/null) == *"\"locked\": false"* ]]; }
    wait_for "S4: Lock1 is not served" served
    busctl --user call org.andromeda.Lock1 /org/andromeda/Lock1 org.andromeda.Lock1 Lock s user > /dev/null
    wait_for "S4: did not lock" is_locked
    crash "S4"; crash "S4"; crash "S4"; is_safe || fail "S4: no safe mode"
    wait_for "S4: the new shell does not know of the lock" is_locked
    sleep 2; no_card || fail "S4: the card opens under the lock screen"
    wtype "$E2E_PASSWORD"; wtype -k Return
    wait_for "S4: did not unlock" is_open
    wait_for "S4: the card does not open after the unlock" card_up
    kill "$lock_pid"; wait "$lock_pid" 2> /dev/null || true
    echo "S4 pass: the card waits for the unlock"
    settle_shell; pid=$(cat "$OUT/shell.pid")
    "$NOCTALIA" msg panel-close > /dev/null; wait_for "S4: the card stays" no_card
    "$NOCTALIA" msg panel-open safe-mode > /dev/null; wait_for "S4: the card does not open" card_up; settle_shell
    wtype -k Return
    wait_for "S4: the shell does not start again" new_shell "$pid"
    wait_for "S4: the shell is not up" ready
  fi

  crash "S5"; crash "S5"; crash "S5"; is_safe || fail "S5: no safe mode"
  crash "S5, fourth"; is_safe || fail "S5: safe mode ended by a crash"
  crash "S5, fifth"; is_bare || fail "S5: two crashes in safe mode do not leave out the settings"
  wait_for "S5: the card does not open" card_up
  settle_shell; stable_grim "$OUT/bare.png"
  echo "S5 pass: a safe mode that crashes comes back with the built-in settings"

  SAVED=$HOME/.local/state/andromeda/shell/overrides.toml
  [[ ! -e $SAVED ]] || mv "$SAVED" "$OUT/saved.toml"
  mkfifo "$SAVED"
  crash "S6"
  [[ $(this_start) == *"stop whoever reads them"* ]] || fail "S6: the settings were read"
  rm "$SAVED"
  [[ ! -e $OUT/saved.toml ]] || mv "$OUT/saved.toml" "$SAVED"
  echo "S6 pass: settings that cannot be read do not keep the desktop away"

  "$NOCTALIA" lock > "$OUT/lock.log" 2>&1 & # its process stays when the shell is gone
  lock_pid=$!
  touch "$OUT/hold"
  kill -SEGV "$(cat "$OUT/shell.pid")"
  notice() { grep -q "the desktop shell is missing" "$OUT/andromeda.log"; }
  WAIT_S=30 wait_for "S7: the compositor does not say so" notice
  "$ANDROMEDA" settle > /dev/null; stable_grim "$OUT/no-shell.png"
  "$ANDROMEDA" msg "shell:default-app-open terminal" > /dev/null || fail "S7: the terminal shortcut does nothing"
  terminal() { "$ANDROMEDA" windows --json | jq -e "length > 0" > /dev/null; }
  wait_for "S7: no terminal opens" terminal
  "$ANDROMEDA" settle > /dev/null; stable_grim "$OUT/no-shell-terminal.png"
  rm "$OUT/hold"
  wait_for "S7: the shell does not come back" ready
  sleep 3.5
  "$ANDROMEDA" settle > /dev/null; stable_grim "$OUT/shell-back.png"
  echo "S7 pass: without a shell the compositor says so, and a terminal opens"

  cp -r "$HOME/.local/state/andromeda/crashes" "$OUT/crashes" 2> /dev/null || true
  kill "$lock_pid" 2> /dev/null || true
  touch "$OUT/stop"
  kill "$(cat "$OUT/shell.pid")"
  wait "$unit_pid" || true
  echo PASS
'
