#!/usr/bin/env bash
# What a plugin holds on a screen is given back. Its service turns the shell's wallpaper off on HEADLESS-1, and its
# panel stays open beside others. Fails when:
#   - the wallpaper does not go, or does not come back once the plugin is disabled,
#   - the panel still counts as open after its screen left the desktop: opening it again must show it on the other one.
# Logs go to $OUT (default ./artifacts/plugin-screens).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/plugin-screens}
source "$(dirname "$0")/lib.sh"
rm -rf "$OUT"
boot_headless 2

PLUGIN=$RUNTIME/home/.local/share/andromeda/shell/plugins/screens
mkdir -p "$PLUGIN" "$RUNTIME/home/.local/state/andromeda/shell"
cat > "$PLUGIN/plugin.toml" << 'TOML'
id         = "e2e/screens"
name       = "Screens"
version    = "1.0.0"
plugin_api = 11
author     = "e2e"

[[service]]
id    = "video"
entry = "video.luau"

[[panel]]
id         = "note"
entry      = "note.luau"
width      = 200
height     = 120
placement  = "floating"
position   = "center"
persistent = true
dismiss_on_outside_click = false
TOML
echo 'andromeda.setWallpaperEnabled("HEADLESS-1", false)' > "$PLUGIN/video.luau"
echo 'panel.render(ui.label({ text = "note" }))' > "$PLUGIN/note.luau"
# lib.sh wrote the [plugins] table first.
sed -i '0,/^\[plugins\]$/s//[plugins]\nenabled = ["e2e\/screens"]/' "$RUNTIME/home/.config/andromeda/shell/config.toml"
printf '[wallpaper.default]\npath = "color:#3060c0"\n' > "$RUNTIME/home/.local/state/andromeda/shell/overrides.toml"

with_noctalia '
  outputs_of() { "$ANDROMEDA" layers --json | jq -r ".[] | select(.namespace == \"$1\" and .mapped) | .output" | sort | paste -sd, -; }
  shows() { [[ $(outputs_of "$1") == "$2" ]]; }
  one_panel() { [[ $(outputs_of andromeda-panel) =~ ^HEADLESS-[12]$ ]]; }

  wait_for "the plugin did not take the wallpaper of HEADLESS-1" shows andromeda-wallpaper HEADLESS-2

  "$NOCTALIA" msg panel-open e2e/screens:note > /dev/null
  wait_for "the panel did not open" one_panel
  gone=$(outputs_of andromeda-panel)
  left=HEADLESS-1
  [[ $gone == HEADLESS-1 ]] && left=HEADLESS-2
  # A mirror is off the desktop, as an unplugged screen is.
  "$DESKTOP_CLIENT" mirror "$gone" "$left"
  wait_for "the panel stayed on a screen that is gone" shows andromeda-panel ""
  settle_shell
  "$NOCTALIA" msg panel-open e2e/screens:note > /dev/null
  wait_for "the panel does not open again on the other screen" shows andromeda-panel "$left"
  "$DESKTOP_CLIENT" clear "$gone"
  wait_for "the screens did not come back as they were" shows andromeda-wallpaper HEADLESS-2

  "$NOCTALIA" msg plugins disable e2e/screens > /dev/null
  wait_for "the wallpaper did not come back when the plugin went" shows andromeda-wallpaper HEADLESS-1,HEADLESS-2
  echo PASS
'
