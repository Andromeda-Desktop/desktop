#!/usr/bin/env bash
# The notice about an app that was closed because memory ran out (closed.rs), against stand-ins for systemd-oomd, the
# compositor and the notification server on private buses: it names the app, joins apps closed together, opens them again,
# and stays away for an app that still runs. The kernel's own kills need a real user manager and are not covered here.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
BIN=${ANDROMEDA_SYSTEM:-$ROOT/system/target/debug/andromeda-system}
OUT=$(mktemp -d /tmp/system-closed.XXXXXX)
PIDS=()
cleanup() { for pid in "${PIDS[@]}"; do kill "$pid" 2>/dev/null || true; done; }
trap cleanup EXIT
fail() { echo "FAIL: $*" >&2; echo "logs: $OUT" >&2; exit 1; }

# Polls a command until its output contains the expected text; deadline in tenths of a second.
until_has() {
  local deadline=$1 expected=$2 out=""; shift 2
  for _ in $(seq "$deadline"); do
    out=$("$@" 2>&1 || true)
    [[ $out == *"$expected"* ]] && return 0
    read -rt 0.1 <> <(:) || true
  done
  fail "$* gave '$out', wanted '$expected'"
}

for bus in system session; do
  dbus-daemon --session --nofork --print-address=3 3>"$OUT/$bus" & PIDS+=($!)
  until_has 50 unix: cat "$OUT/$bus"
done
DBUS_SYSTEM_BUS_ADDRESS=$(head -n1 "$OUT/system")
DBUS_SESSION_BUS_ADDRESS=$(head -n1 "$OUT/session")
export DBUS_SYSTEM_BUS_ADDRESS DBUS_SESSION_BUS_ADDRESS
cat >"$OUT/apps" <<'EOF'
app-browser@1.service org.example.Browser 0 0 0
app-notes-7.scope notes 1 0 300
app-music-8.scope org.example.Music 1 1 0
app-chat-9.scope org.example.Chat 1 0 3600000
app-build-10.scope - 0 0 0
EOF
python3 "$ROOT/system/tests/mock_notifications.py" "$OUT/notes.log" "$DBUS_SESSION_BUS_ADDRESS" >"$OUT/notes.out" 2>&1 &
PIDS+=($!)
python3 "$ROOT/system/tests/mock_closed.py" "$DBUS_SESSION_BUS_ADDRESS" "$OUT/apps" >"$OUT/mock.out" 2>&1 & PIDS+=($!)
until_has 50 ready cat "$OUT/notes.out"
until_has 50 ready cat "$OUT/mock.out"
mkdir -p "$OUT/bin" "$OUT/data/applications"
printf '#!/bin/sh\necho "$@" >> "%s/opened.log"\n' "$OUT" >"$OUT/bin/andromeda-shell"
chmod +x "$OUT/bin/andromeda-shell"
printf '[Desktop Entry]\nName=Browser\nName[ne]=ब्राउजर\nExec=browser\n' >"$OUT/data/applications/org.example.Browser.desktop"
printf '[Desktop Entry]\nName=Notes\nExec=notes\nStartupWMClass=notes\n' >"$OUT/data/applications/org.example.Notes.desktop"
touch "$OUT/notes.log" "$OUT/opened.log"
PATH=$OUT/bin:$PATH XDG_STATE_HOME=$OUT XDG_CONFIG_HOME=$OUT XDG_DATA_HOME=$OUT/data LC_ALL=ne_NP.UTF-8 \
  ANDROMEDA_RULES_DIR=$ROOT/system/data/rules "$BIN" --session >"$OUT/session.log" 2>&1 & PIDS+=($!)
explain() {
  busctl --address="$DBUS_SESSION_BUS_ADDRESS" call org.andromeda.System1 /org/andromeda/System1/Explain \
    org.andromeda.System1.Explain List t 0
}
until_has 50 'aa{sv}' explain
until_has 50 org.freedesktop.oom1.Manager busctl --address="$DBUS_SYSTEM_BUS_ADDRESS" call org.freedesktop.DBus \
  /org/freedesktop/DBus org.freedesktop.DBus.Debug.Stats GetAllMatchRules
closed() {
  busctl --address="$DBUS_SYSTEM_BUS_ADDRESS" call org.freedesktop.oom1 /org/freedesktop/oom1 dsk.test.Closed Kill s "$1"
}
# One that still shows its window, one that waits in the tray, and a job without a window: no notice.
closed app-music-8.scope
closed app-chat-9.scope
closed app-build-10.scope
closed app-browser@1.service
until_has 120 'notify 1 ब्राउजर was closed reopen,Open Again memory.closed' cat "$OUT/notes.log"
until_has 10 '"memory.closed"' explain
# The next one within a minute joins the notice; its helper still runs, its window went with it.
closed app-notes-7.scope
until_has 120 'ब्राउजर and Notes were closed' cat "$OUT/notes.log"
[ "$(grep -c '^notify' "$OUT/notes.log")" = 2 ] || fail "a notice for an app that still runs: $(cat "$OUT/notes.log")"
busctl --address="$DBUS_SESSION_BUS_ADDRESS" call org.freedesktop.Notifications /org/freedesktop/Notifications \
  dsk.test.Notifications Invoke us 2 reopen
until_has 30 'msg app-launch org.example.Notes' cat "$OUT/opened.log"
grep -qx 'msg app-launch org.example.Browser' "$OUT/opened.log" || fail "the browser was not opened again"
echo "closed_bus: ok"
