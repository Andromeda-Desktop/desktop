#!/usr/bin/env bash
# Baseline, not a pass/fail regression for visual menu contents.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/vlc-xwayland-menu}
source "$(dirname "$0")/lib.sh"
export LC_ALL=C ANDROMEDA_LOG_LEVEL=debug
boot_headless 1
# Explicit ungrouped macOS menu strip, independent of saved desktop preferences.
cat >> "$RUNTIME/home/.config/andromeda/shell/config.toml" <<'CONFIG'

[bar.default]
position = "top"
islands = false
start = ["brand", "macos_app"]
center = []
end = ["macos_clock"]
thickness = 32
margin_ends = 0
margin_edge = 0
CONFIG
with_noctalia '
  # The entire bus is private. Begin tracing before VLC starts.
  stdbuf -oL dbus-monitor --session > "$OUT/session-bus.log" 2>&1 &
  monitor=$!
  monitor_ready() { grep -q "^signal " "$OUT/session-bus.log"; }
  wait_for "private bus monitoring did not start" monitor_ready
  export DISPLAY=$(sed -nE "s/.*Xwayland listening on DISPLAY=(:[0-9]+).*/\1/p" "$OUT/andromeda.log" | head -n1)
  [[ "$DISPLAY" =~ ^:[0-9]+$ ]] || { echo "No compositor XWayland display"; exit 1; }
  export QT_QPA_PLATFORM=xcb QT_QPA_PLATFORMTHEME=xdgdesktopportal
  timeout 3s busctl --user status com.canonical.AppMenu.Registrar > "$OUT/registrar-owner.txt"
  dpkg-query -W vlc vlc-plugin-qt xwayland > "$OUT/versions.txt"
  vlc --no-one-instance --no-qt-minimal-view --no-qt-privacy-ask > "$OUT/vlc.log" 2>&1 &
  vlc_focused() {
    "$ANDROMEDA" windows --json > "$OUT/windows.json" &&
      jq -e ".[] | select(.focused and (.title | startswith(\"VLC\"))) | .x11_window_id | select(type == \"number\" and . > 0)" \
      "$OUT/windows.json" > "$OUT/focused-xid.txt"
  }
  WAIT_S=20 wait_for "stock VLC XWayland window did not take focus" vlc_focused
  xid=$(cat "$OUT/focused-xid.txt")
  timeout 5s xprop -id "$xid" WM_CLASS _NET_WM_NAME _NET_WM_PID > "$OUT/xprop.txt"
  # Capture shell-originated calls for a bounded window before probing the exporter ourselves.
  sleep 4
  timeout 5s "$NOCTALIA" msg status > "$OUT/shell-status.txt" || true
  timeout 5s "$ANDROMEDA" settle > /dev/null || true
  timeout 5s grim "$OUT/mac-bar.png" || true
  grep -E "^method call .*member=(RegisterWindow|GetLayout)|^error " "$OUT/session-bus.log" > "$OUT/automatic-calls.txt" || true
  printf "\nBEGIN explicit diagnostic calls for XID %s\n" "$xid"
  registrar=com.canonical.AppMenu.Registrar
  path=/com/canonical/AppMenu/Registrar
  if timeout 6s gdbus call --session --dest "$registrar" --object-path "$path" --method "$registrar.GetMenuForWindow" "$xid" > "$OUT/menu-address.txt" 2>&1; then
    # gdbus returns a tuple (owner, objectpath path), both in single quotes.
    owner=$(cut -d "'"'"'" -f2 "$OUT/menu-address.txt")
    object=$(cut -d "'"'"'" -f4 "$OUT/menu-address.txt")
    if [[ "$owner" =~ ^:[0-9]+\.[0-9]+$ && "$object" =~ ^/[a-zA-Z0-9_/]+$ ]]; then
      timeout 6s gdbus call --session --dest "$owner" --object-path "$object" --method com.canonical.dbusmenu.GetLayout \
        0 1 "[]" > "$OUT/menu-layout.txt" 2>&1 || true
    fi
  fi
  kill "$monitor"
  wait "$monitor" || true
  cat "$OUT/focused-xid.txt" "$OUT/menu-address.txt"
  [[ ! -e "$OUT/menu-layout.txt" ]] || cat "$OUT/menu-layout.txt"
'
