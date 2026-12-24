#!/usr/bin/env bash
# Settings, Notifications: the Focus card, and the page behind a Focus. A row of that page opens it from outside
# (settings-open entry:<path>), also while Settings is closed, and every Focus has a page of its own. Shots go to $OUT
# (default ./artifacts/settings-focus).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/settings-focus}
source "$(dirname "$0")/lib.sh"
mkdir -p "$OUT"
export OUT
boot_headless 1
mkdir -p "$RUNTIME/home/.local/state/andromeda/shell"
cat > "$RUNTIME/home/.local/state/andromeda/shell/settings.toml" <<'TOML'
[notification.focus.sleep]
apps = ["org.gnome.clocks", "firefox"]
[notification.focus_trigger.sleep]
start = "22:00"
end = "7:00"
TOML

with_noctalia '
  fail() { echo "FAIL: $*" >&2; exit 1; }
  shot() { "$NOCTALIA" msg settings-open "$1" > /dev/null; sleep 1.5; grim -g "0,40 1280x680" "$OUT/$2.png"; }  # real time: repaint
  shot entry:notification.focus.sleep.apps 1-sleep
  shot notifications 2-notifications
  shot entry:notification.focus.work.apps 3-work
  shot entry:notification.focus_trigger.sleep.days 4-sleep-days
  cmp -s "$OUT/1-sleep.png" "$OUT/2-notifications.png" && fail "the page behind Sleep did not open"
  cmp -s "$OUT/2-notifications.png" "$OUT/3-work.png" && fail "the page behind Work did not open"
  cmp -s "$OUT/1-sleep.png" "$OUT/3-work.png" && fail "Sleep and Work show the same page"
  echo PASS
'
