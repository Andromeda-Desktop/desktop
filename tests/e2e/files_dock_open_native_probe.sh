#!/usr/bin/env bash
# Temporary verification carrier: real shell Dock press, real Files and headless compositor.
set -euo pipefail
OUT=$(realpath -m "${OUT:-$PWD/artifacts/files-dock-open-native}")
source "$(dirname "$0")/lib.sh"
FILES=${FILES:-$ROOT/apps/files/build/andromeda-files}
POINTER=$ROOT/compositor/build-debug/tests/pointer-client
APP=dev.andromeda.Files
boot_headless 1
mkdir -p "$RUNTIME/home/.local/share/applications"
sed "s|^Exec=andromeda-files %U$|Exec=$FILES %U|" "$ROOT/apps/files/data/$APP.desktop" \
  > "$RUNTIME/home/.local/share/applications/$APP.desktop"
cat >> "$RUNTIME/home/.config/andromeda/shell/config.toml" <<'DOCK'

[dock]
enabled = true
position = "bottom"
auto_hide = false
smart_auto_hide = false
magnification = false
show_running = true
pinned = ["dev.andromeda.Files"]
DOCK
export FILES POINTER APP ANDROMEDA_LOG_LEVEL=debug DESK_DOCK_GEOMETRY=1
with_noctalia '
  WAIT_S=10
  snapshot() {
    local tag=$1
    "$ANDROMEDA" windows --json > "$OUT/$tag-windows.json"
    "$ANDROMEDA" layers --json > "$OUT/$tag-layers.json"
    grim "$OUT/$tag.png"
  }
  owner() {
    gdbus call --session --timeout 3 -d org.freedesktop.DBus -o /org/freedesktop/DBus \
      -m org.freedesktop.DBus.GetNameOwner "$APP" 2>/dev/null
  }
  count() {
    "$ANDROMEDA" windows --json | jq -e --arg app "$APP" --argjson n "$1" \
      "[.. | objects | select(.app_id? == \$app)] | length == \$n" >/dev/null
  }
  focused() { "$ANDROMEDA" focused-window | grep -Fq "$APP"; }
  dock() {
    "$ANDROMEDA" layers --json | jq -ce \
      "[.. | objects | select(.namespace? == \"noctalia-dock\" and .mapped)][0] | objects"
  }
  rect() {
    awk -v id="$APP" '"'"'index($0, "dock item " id " ") { line=$0 }
      END { if (line == "") exit 1; n=split(line, f); print f[n-3], f[n-2], f[n-1], f[n] }'"'"' "$OUT/noctalia.log"
  }
  click_files() {
    local layer x y width height
    wait_for "Dock layer did not map" dock >/dev/null
    wait_for "Dock did not lay out Files" rect >/dev/null
    settle_shell
    layer=$(dock)
    read -r x y width height <<<"$(rect)"
    [[ $width -gt 0 && $height -gt 0 ]]
    x=$((x + $(jq .x <<<"$layer") + width / 2))
    y=$((y + $(jq .y <<<"$layer") + height / 2))
    "$POINTER" 1280 720 move "$x" "$y" press 272 release 272 > /dev/null
  }
  "$FILES" --service >"$OUT/files-service.log" 2>&1 &
  pid=$!
  wait_for "Files service did not own its app name" owner >/dev/null
  first=$(owner)
  count 0
  "$ANDROMEDA" config set general.focus_on_activate false > /dev/null
  click_files
  wait_for "Dock click did not present the windowless Files owner" count 1
  wait_for "Dock click did not focus Files" focused
  [[ "$(owner)" == "$first" ]]
  snapshot first-dock-click

  "$POINTER" 1280 720 keyboard-only mod logo tap 16 mod none >/dev/null
  wait_for "Super+Q did not close Files" count 0
  click_files
  wait_for "Dock click after Super+Q did not reopen Files" count 1
  wait_for "Dock click after Super+Q did not focus Files" focused
  [[ "$(owner)" == "$first" ]]
  snapshot warm-dock-reopen

  kill -TERM "$pid"
  wait "$pid"
  wait_for "Files did not unmap after SIGTERM" count 0
  if owner; then echo "FAIL: old Files owner survived SIGTERM" >&2; exit 1; fi
  click_files
  wait_for "Dock could not launch Files with no existing owner" count 1
  wait_for "Cold Dock launch did not focus Files" focused
  wait_for "Cold Dock launch did not own the app name" owner >/dev/null
  second=$(owner)
  [[ "$second" != "$first" ]]
  snapshot cold-dock-launch
'
echo "pass files_dock_open_native_probe"
