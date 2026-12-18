#!/usr/bin/env bash
# A real click on the Control Center settings button brings an open Settings window forward from another
# workspace. The same window stays put for a plain IPC open (utility_window_intent.sh).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/utility-window-click}
source "$(dirname "$0")/lib.sh"
export POINTER=$ROOT/compositor/build-debug/tests/pointer-client ANDROMEDA_LOG_LEVEL=debug
boot_headless 1
run "$ANDROMEDA" log-level debug > /dev/null

with_noctalia '
  fail() { echo "FAIL: $*" >&2; exit 1; }
  app=dev.noctalia.Noctalia
  window() { "$ANDROMEDA" windows --json | jq -c --arg app "$app" "[.[] | select(.app_id == \$app)]"; }
  mapped() { [[ $(window | jq length) == 1 ]]; }
  hidden() { window | jq -e "length == 1 and (.[0].visible | not)" > /dev/null; }
  forward() { window | jq -e "length == 1 and .[0].visible and .[0].active" > /dev/null; }
  active_ws() { "$ANDROMEDA" workspaces --json | jq -r ".[] | select(.active) | .id"; }
  shown() { [[ $("$NOCTALIA" msg panel-state) == "control-center quick" ]]; }

  "$NOCTALIA" msg settings-open about > /dev/null
  WAIT_S=5 wait_for "Settings did not open" mapped
  ws1=$(active_ws)
  "$ANDROMEDA" msg workspace-next > /dev/null
  settle_shell
  [[ $(active_ws) != "$ws1" ]] || fail "fixture failed to switch workspaces"
  WAIT_S=5 wait_for "Settings did not become hidden" hidden

  "$NOCTALIA" msg panel-open control-center quick > /dev/null
  WAIT_S=5 wait_for "no quick page" shown
  sleep 1.3
  read -r px py pw ph other <<< "$("$NOCTALIA" msg panel-rect)"
  before=$(wc -l < "$OUT/andromeda.log")
  # The settings button is the footer icon second from the right.
  x=$((px + pw - 69)) y=$((py + ph - 20))
  "$POINTER" 1280 720 move "$x" "$y" pause 80 click 272 > /dev/null
  WAIT_S=5 wait_for "the click did not bring Settings forward" forward
  [[ $(active_ws) == "$ws1" ]] || fail "the click did not switch to the Settings workspace"
  [[ $(window | jq length) == 1 ]] || fail "the click opened a second Settings window"
  tail -n +"$((before + 1))" "$OUT/andromeda.log" | grep "xdg-activation policy target_app_id=.$app" > "$OUT/policy.txt" \
    || fail "the compositor saw no activation for Settings"
  grep -q "trusted=true.*input_backed=true.*action=focus" "$OUT/policy.txt" || fail "the activation was not input backed"
  echo "PASS: click on the Control Center settings button raised hidden Settings from workspace $(active_ws)"
'
echo PASS
