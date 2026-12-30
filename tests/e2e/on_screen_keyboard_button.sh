#!/usr/bin/env bash
# The on-screen keyboard on a computer without a touch screen: Super+Alt+K opens and closes it, and its button in the
# bar, which hides there, shows once Settings says Always and does the same. In the bars of all three layouts. Add Widget
# shows it too.
# Shots go to $OUT (default ./artifacts/on-screen-keyboard-button).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/on-screen-keyboard-button}
source "$(dirname "$0")/lib.sh"
boot_headless 1
printf '\n[layout]\nmode = "floating"\n' >> "$RUNTIME/andromeda.toml"
run "$ANDROMEDA" msg config-reload > /dev/null
printf '\n[weather]\nenabled = false\n' >> "$RUNTIME/home/.config/andromeda/shell/config.toml"

export STATE=$RUNTIME/home/.local/state/andromeda/shell/overrides.toml

BEFORE_NOCTALIA=start_a11y_bus with_noctalia '
  fail() { echo "FAIL: $*" >&2; exit 1; }
  open() { "$ANDROMEDA" layers --json | jq -e "any(.[]; .namespace == \"andromeda-on-screen-keyboard\" and .mapped)" > /dev/null; }
  closed() { ! open; }
  # Super+Alt+K, as a keyboard sends it.
  shortcut() {
    "$ANDROMEDA" seat-key-test press 125
    "$ANDROMEDA" seat-key-test press 56
    "$ANDROMEDA" seat-key-test tap 37
    "$ANDROMEDA" seat-key-test release 56
    "$ANDROMEDA" seat-key-test release 125
    settle_shell
  }
  shows() { python3 -I - "$1" <<< "
import sys, gi
gi.require_version(\"Atspi\", \"2.0\")
from gi.repository import Atspi
def walk(node):
    yield node
    for i in range(node.get_child_count()):
        child = node.get_child_at_index(i)
        if child is not None:
            yield from walk(child)
desktop = Atspi.get_desktop(0)
apps = [desktop.get_child_at_index(i) for i in range(desktop.get_child_count())]
sys.exit(not any(
    node.get_name() == sys.argv[1] and node.get_state_set().contains(Atspi.StateType.SHOWING)
    for app in apps if app is not None and app.get_name() == \"andromeda-shell\" for node in walk(app)))"; }
  hidden() { ! shows "$1"; }
  button="On-Screen Keyboard"

  # Settings, Accessibility, Typing: Its button in the System Bar.
  choose() {
    "$NOCTALIA" msg settings-open accessibility > /dev/null
    settle_shell
    press Typing
    press "$1"
    stable_grim "$OUT/$layout-settings.png"
    "$NOCTALIA" msg settings-close > /dev/null
    settle_shell
  }

  WAIT_S=10
  shortcut
  wait_for "Super+Alt+K did not open the keyboard" open
  shortcut
  wait_for "Super+Alt+K did not close the keyboard" closed

  for layout in andromeda macos windows; do
    applied() { [[ $("$NOCTALIA" msg desktop-layout-set "$layout") == ok ]]; }
    poll_for 10 applied || fail "the layout $layout did not apply"
    settle_shell
    wait_for "$layout: the button shows without a touch screen" hidden "$button"
    stable_grim "$OUT/$layout-without.png"

    choose Always
    wait_for "$layout: the button does not show once Settings says Always" shows "$button"
    stable_grim "$OUT/$layout-button.png"

    press "$button"
    wait_for "$layout: the button did not open the keyboard" open
    stable_grim "$OUT/$layout-open.png"
    press "$button"
    wait_for "$layout: the button did not close the keyboard" closed
    choose "With a Touch Screen"
    wait_for "$layout: the button stayed on a computer without a touch screen" hidden "$button"
  done

  # Add Widget shows the button that the bar has out of sight, and puts no second one beside it.
  before=$(grep -c on_screen_keyboard "$STATE")
  "$NOCTALIA" msg settings-open bar > /dev/null
  settle_shell
  press "Add Widget"
  wtype "on-screen"
  sleep 0.5 # real time: the list filters as the text comes
  settle_shell
  stable_grim "$OUT/add-widget.png"
  wtype -k Return
  always() { grep -A3 "widget.on_screen_keyboard" "$STATE" | grep -q "show = .always"; }
  wait_for "Add Widget did not turn the button on" always
  "$NOCTALIA" msg settings-close > /dev/null
  settle_shell
  wait_for "Add Widget did not show the button" shows "$button"
  # The table of the widget is the only new mention.
  (($(grep -c on_screen_keyboard "$STATE") <= before + 1)) || fail "Add Widget put a second button on the bar"
'
echo "PASS; artifacts: $OUT"
