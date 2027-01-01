#!/usr/bin/env bash
# Automatic title bars: a window whose app leaves its frame to us has one in every layout; an app that draws its own, or
# never negotiates, has none.
set -euo pipefail
source "$(dirname "$ANDROMEDA_HARNESS_LIB")/title_bar.sh"
title_bar_config
sed -i '/^\[appearance.title_bar\]$/ { n; s/mode = "[^"]*"/mode = "auto"/; }' "$ANDROMEDA_CONFIG"
"$ANDROMEDA" msg config-reload > /dev/null

spawn() { env ${2:+XDG_DECORATION=$2} "$ANDROMEDA_FRACTIONAL_CLIENT" "$1" 480 300 > /dev/null 2>&1 & }

for layout in scrolling floating; do
  "$ANDROMEDA" msg "workspace-set-layout:$layout" > /dev/null
  spawn "auto-server-$layout" server
  spawn "auto-client-$layout" client
  spawn "auto-silent-$layout"
  title_bar_wait_field "auto-server-$layout" title_bar true
  title_bar_wait_field "auto-client-$layout" title_bar false
  title_bar_wait_field "auto-silent-$layout" title_bar false
  title_bar_wait_field auto-server-scrolling title_bar true
done

# An app drops its decoration object before its window goes. No commit follows, so the bar stays as it was.
mkfifo "$ANDROMEDA_RUNTIME_DIR/closing.fifo"
exec 7<> "$ANDROMEDA_RUNTIME_DIR/closing.fifo"
sed -i '/^\[appearance.title_bar\]$/ { n; s/mode = "[^"]*"/mode = "on"/; }' "$ANDROMEDA_CONFIG"
"$ANDROMEDA" msg config-reload > /dev/null
env DECORATION_CONTROL=1 XDG_DECORATION=client "$ANDROMEDA_FRACTIONAL_CLIENT" auto-closing 480 300 <&7 > /dev/null 2>&1 &
title_bar_wait_field auto-closing title_bar false
"$ANDROMEDA" settle > /dev/null
echo 'xdg drop' >&7
echo 'title auto-dropped' >&7
title_bar_wait_field auto-dropped title_bar false
echo "automatic title bars follow what each app asks for, in every layout, until its window has gone"
