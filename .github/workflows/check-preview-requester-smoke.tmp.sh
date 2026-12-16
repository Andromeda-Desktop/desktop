#!/usr/bin/env bash
# Isolated legacy window lifetime: a one-shot sender exits before the user dismisses Preview.
set -euo pipefail
export XDG_RUNTIME_DIR=$(mktemp -d)
export WLR_BACKENDS=headless WLR_HEADLESS_OUTPUTS=1 WLR_LIBINPUT_NO_DEVICES=1 WLR_RENDERER=pixman LIBGL_ALWAYS_SOFTWARE=1
trap 'rc=$?; if (( rc )); then cat "$XDG_RUNTIME_DIR"/{sway,preview}.log; fi; kill $(jobs -p) 2>/dev/null || true' EXIT
printf 'xwayland disable\noutput HEADLESS-1 mode 1600x1000\n' > "$XDG_RUNTIME_DIR/sway.conf"
sway -c "$XDG_RUNTIME_DIR/sway.conf" > "$XDG_RUNTIME_DIR/sway.log" 2>&1 &
for i in {1..60}; do
  compgen -G "$XDG_RUNTIME_DIR/sway-ipc.*.sock" > /dev/null && compgen -G "$XDG_RUNTIME_DIR/wayland-*" > /dev/null && break
  sleep .1
done
export SWAYSOCK=$(find "$XDG_RUNTIME_DIR" -type s -name 'sway-ipc.*.sock' -print -quit)
export WAYLAND_DISPLAY=$(find "$XDG_RUNTIME_DIR" -type s -name 'wayland-*' -printf '%f\n' -quit)
test -n "$SWAYSOCK" && test -n "$WAYLAND_DISPLAY"
# Keep a keyboard present so the seat is bound before the first short input replay.
wtype -s 60000 &
printf '\000\177\001\377' > "$XDG_RUNTIME_DIR/sample.bin"
/tmp/b/andromeda-preview > "$XDG_RUNTIME_DIR/preview.log" 2>&1 &
gdbus wait --session --timeout=10 org.gnome.NautilusPreviewer
gdbus call --session --dest org.gnome.NautilusPreviewer --object-path /org/gnome/NautilusPreviewer \
    --method org.gnome.NautilusPreviewer2.ShowFile "file://$XDG_RUNTIME_DIR/sample.bin" '' false
count_preview() { swaymsg -rt get_tree | jq '[.. | objects | select(.app_id? == "andromeda-preview")] | length'; }
for i in {1..50}; do [[ $(count_preview) == 1 ]] && break; sleep .1; done
[[ $(count_preview) == 1 ]]
swaymsg '[app_id="^andromeda-preview$"] focus'
grep -q 'keyboard: bound' "$XDG_RUNTIME_DIR/preview.log"
full() { swaymsg -rt get_tree | jq '[.. | objects | select(.app_id? == "andromeda-preview")][0].fullscreen_mode // -1'; }
wtype -s 200 -k f -s 200
for i in {1..50}; do [[ $(full) == 1 ]] && break; sleep .1; done
[[ $(full) == 1 ]]
wtype -s 200 -k Escape -s 200
for i in {1..50}; do [[ $(full) == 0 ]] && break; sleep .1; done
[[ $(full) == 0 ]]
wtype -s 200 -k Escape -s 200
for i in {1..50}; do [[ $(count_preview) == 0 ]] && break; sleep .1; done
[[ $(count_preview) == 0 ]]
echo 'PASS: legacy preview preserves F -> fullscreen, Escape -> exit, Escape -> close after sender exits'
