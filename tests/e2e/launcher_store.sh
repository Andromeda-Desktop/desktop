#!/usr/bin/env bash
# Installing from search end to end, over a stand-in for the store's service: search asks once before it starts the
# store, which would contact Flathub. After a yes "krita" and Enter start one install, its row stops at 62 % with the
# launcher open, Enter lists Cancel, and a finished app takes the row's place and opens. An install that ends with the
# launcher closed says so in a notification. Shots and the log go to $OUT.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/launcher-store}
E2E_DIR=$(cd "$(dirname "$0")" && pwd)
source "$E2E_DIR/lib.sh"
STUB=$RUNTIME/store
mkdir -p "$STUB" "$RUNTIME/dbus-services" "$RUNTIME/home/.local/share"
ln -s "$STUB/applications" "$RUNTIME/home/.local/share/applications"
mkdir "$STUB/applications"
export STUB
sed "s|</busconfig>|<servicedir>$RUNTIME/dbus-services</servicedir></busconfig>|" \
  "$E2E_DIR/private-bus.conf" > "$RUNTIME/activation-bus.conf"
cat > "$RUNTIME/dbus-services/org.andromeda.Store1.service" <<SERVICE
[D-BUS Service]
Name=org.andromeda.Store1
Exec=/usr/bin/python3 -I "$E2E_DIR/store_stub.py" "$STUB"
SERVICE
PRIVATE_BUS_CONFIG="$RUNTIME/activation-bus.conf" boot_headless 1

export ANDROMEDA_LOG_LEVEL=debug
with_noctalia '
  WAIT_S=5
  called() { grep -qx "$1" "$STUB/calls" 2> /dev/null; }
  store_jobs() { gdbus call --session -d org.andromeda.Store1 -o /org/andromeda/Store1 -m org.freedesktop.DBus.Properties.Get org.andromeda.Store1 Jobs; }
  sheet() { "$ANDROMEDA" layers --json | jq -e "[.. | objects | select(.namespace? == \"andromeda-panel\" and .mapped == true)] | length > 0" > /dev/null; }

  runs() { [[ $(gdbus call --session -d org.freedesktop.DBus -o /org/freedesktop/DBus -m org.freedesktop.DBus.NameHasOwner org.andromeda.Store1) == *true* ]]; }
  open_launcher krita
  sleep 1; settle_shell; grim "$OUT/question.png"
  if runs; then echo "search started the store before the user said yes" >&2; exit 1; fi
  # Enter lists the answers, the yes first.
  wtype -k Return; settle_shell; grim "$OUT/answers.png"
  if runs; then echo "Enter on the question counted as a yes" >&2; exit 1; fi
  wtype -k Return
  wait_for "a yes did not start the store" runs
  sleep 1; settle_shell; grim "$OUT/found.png" # the size comes a moment after the row
  wtype -k Return
  wait_for "Enter on Krita did not install it" called "Install org.kde.krita"
  wait_for "the install did not get to 62%" eval "[[ \$(store_jobs) == *88040000* ]]"
  settle_shell; grim "$OUT/installing.png"
  sheet || { echo "the launcher closed on an install" >&2; exit 1; }
  # Enter lists what can be done about it, and Cancel is all there is.
  wtype -k Return; settle_shell; grim "$OUT/cancel.png"
  wtype -k Return
  wait_for "Cancel did not reach the store" called "Cancel 1"
  settle_shell

  # Again, to the end: the app takes the place of its row, and Enter opens it.
  wtype -k Return
  wait_for "a second install did not start" eval "[[ \$(grep -c Install \"$STUB/calls\") == 2 ]]"
  touch "$STUB/go"
  wait_for "the app did not arrive" test -e "$STUB/applications/org.kde.krita.desktop"
  sleep 1; settle_shell; grim "$OUT/installed.png"
  wtype -k Return
  wait_for "Enter did not open the new app" test -e "$STUB/started"
  [[ $(grep -c Install "$STUB/calls") == 2 ]] || { echo "Enter on the new app installed it again" >&2; exit 1; }

  # A program Linux has no version of.
  rm "$STUB/go"
  open_launcher photoshop
  sleep 1; settle_shell; grim "$OUT/instead.png"
  wtype -k Return
  wait_for "Enter did not install GIMP" called "Install org.gimp.GIMP"
  "$NOCTALIA" msg panel-close > /dev/null
  # The launcher is closed: the bar says what installs and how far it is, until it is done.
  in_bar() { "$NOCTALIA" msg live-places | grep -q "GIMP.*%"; }
  wait_for "the bar does not show the install" in_bar
  settle_shell; grim "$OUT/in-bar.png"
  touch "$STUB/go"
  wait_for "GIMP did not arrive" test -e "$STUB/applications/org.gimp.GIMP.desktop"
  sleep 1; settle_shell; grim "$OUT/told.png"
  if in_bar; then echo "the bar still shows an install that is done" >&2; exit 1; fi
  [[ $("$NOCTALIA" msg notification-dismiss-latest) == ok ]] \
    || { echo "no notification for an install that ended behind a closed launcher" >&2; exit 1; }
'
echo "PASS; artifacts: $OUT"
