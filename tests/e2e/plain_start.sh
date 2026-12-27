#!/usr/bin/env bash
# The window system after two crashes in a minute (compositor/src/config/plain_start.h), with the whole desktop on it.
# P1: it starts plain: the user's window rule is off, the settings file is as it was, and panels are solid.
# P2: a notice says why; its button brings the user's settings back at once, and the notice goes.
# P3: without those crashes it starts as the user set it up, with no notice.
# Writes noctalia.log, andromeda.log and pictures to $OUT (default ./artifacts/plain-start).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/plain-start}
source "$(dirname "$0")/lib.sh"
rm -rf "$OUT"; mkdir -p "$OUT"
# As systemd starts it after two crashes: SYSTEMD_EXEC_PID names the compositor itself, and the unit counted them.
REAL=$ANDROMEDA
cat > "$RUNTIME/started-by-systemd" << SH
#!/bin/sh
if [ -n "\$CRASHES" ]; then read -r up idle < /proc/uptime; printf '%s\n%s\n' "\$up" "\$up" > "\$XDG_RUNTIME_DIR/andromeda-compositor-crashes"; fi
cat >> "$RUNTIME/andromeda.toml" << 'TOML'

[[window_rule]]
app_id = "plain.test"
default_floating = true
TOML
export SYSTEMD_EXEC_PID=\$\$
exec "$REAL" "\$@"
SH
chmod +x "$RUNTIME/started-by-systemd"

ANDROMEDA=$RUNTIME/started-by-systemd
export CRASHES=${CRASHES-2}
boot_headless 1
ANDROMEDA=$REAL
export CRASHES SEAT_LOG=${SEAT_LOG:-$(dirname "$DESKTOP_CLIENT")/seat-log-client}
with_noctalia '
  fail() { echo "FAIL: $*" >&2; grim "$OUT/fail.png" || true; exit 1; }
  WAIT_S=10
  transparency() { "$NOCTALIA" msg status > /dev/null; grep "live appearance" "$OUT/noctalia.log" | tail -n 1; }
  solid() { [[ $(transparency) == *"reduce_transparency=true"* ]]; }
  glass() { [[ $(transparency) == *"reduce_transparency=false"* ]]; }
  floating() {
    SEAT_LOG_APP_ID=plain.test "$SEAT_LOG" key-window > /dev/null 2>&1 &
    local window=$! found=""
    mapped() { found=$("$ANDROMEDA" windows --json | jq -r ".[] | select(.app_id == \"plain.test\") | .floating"); [[ -n $found ]]; }
    wait_for "the window did not open" mapped
    kill "$window"; wait "$window" 2> /dev/null || true
    [[ $found == "$1" ]]
  }
  picture() { "$ANDROMEDA" settle > /dev/null; sleep 0.5; "$ANDROMEDA" settle > /dev/null; grim "$OUT/$1.png"; }
  config=$(sha256sum "$RUNTIME/andromeda.toml")

  if [[ -z $CRASHES ]]; then
    wait_for "P3: the panels are solid" glass
    floating true || fail "P3: the window rule is off"
    sleep 4
    [[ $("$NOCTALIA" msg notification-action-latest again) != ok ]] || fail "P3: a notice without a crash"
    echo "P3 pass: a normal start has everything and no notice"
    exit 0
  fi
  wait_for "P1: the panels are not solid" solid
  floating false || fail "P1: the window rule works in a plain start"
  [[ $(sha256sum "$RUNTIME/andromeda.toml") == "$config" ]] || fail "P1: the settings file changed"
  echo "P1 pass: a plain start leaves the extras out and the file alone"

  sleep 3
  picture plain
  pressed() { [[ $("$NOCTALIA" msg notification-action-latest again 2>&1) == ok ]]; }
  wait_for "P2: no notice with a way back" pressed
  wait_for "P2: the panels stay solid" glass
  back() { grep -q "settings are back after a plain start" "$OUT/andromeda.log"; }
  wait_for "P2: the compositor stays plain" back
  floating true || fail "P2: the window rule did not come back"
  gone() { [[ $("$NOCTALIA" msg notification-action-latest again 2>&1) != ok ]]; }
  wait_for "P2: the notice stays" gone
  picture back
  echo "P2 pass: one press brings the settings back"
'
if [[ -n $CRASHES ]]; then
  CRASHES="" OUT=$OUT/normal "$0"
fi
