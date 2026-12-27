#!/usr/bin/env bash
# A scheduled Focus brings its color scheme when it starts and takes it back when it ends, both at the clock's minute
# and with nothing else happening. Takes up to 3 minutes of real time.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/focus-schedule}
source "$(dirname "$0")/lib.sh"
mkdir -p "$OUT"
boot_headless 1
mkdir -p "$RUNTIME/home/.local/state/andromeda/shell"
now=$(date +%s)
cat > "$RUNTIME/home/.local/state/andromeda/shell/settings.toml" <<TOML
[theme]
mode = "light"
[notification.focus.work]
scheme = "dark"
[notification.focus_trigger.work]
start = "$(date -d "@$((now + 90))" +%H:%M)"
end = "$(date -d "@$((now + 150))" +%H:%M)"
TOML

with_noctalia '
  fail() { echo "FAIL: $*" >&2; exit 1; }
  focus_is() { [[ $("$NOCTALIA" msg focus-status | jq -r .id) == "$1" ]]; }
  scheme_is() { [[ $("$NOCTALIA" msg theme-mode-get) == "$1" ]]; }
  wait_for "the test starts in a Focus" focus_is null
  wait_for "the test does not start light" scheme_is light
  WAIT_S=100 wait_for "the Focus did not start" focus_is work
  WAIT_S=5 wait_for "the Focus started without its color scheme" scheme_is dark
  WAIT_S=70 wait_for "the Focus did not end" focus_is null
  WAIT_S=5 wait_for "the Focus ended and left its color scheme on" scheme_is light
  echo PASS
'
