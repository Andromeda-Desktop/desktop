#!/usr/bin/env bash
# Terminal UX walkthrough on a clean home (default settings), bash, headless 1280x720.
# CASE = first | find | paste | menu | close | sessions | prefs | misc | redo | finish
set -euo pipefail
WT=$(cd "$(dirname "$0")/../../../.." && pwd -P)
OUT=${OUT:-$(pwd)/artifacts/term-audit/$CASE}
export ANDROMEDA=${ANDROMEDA:-/usr/bin/andromeda}
source "$WT/tests/e2e/lib.sh"
TERMINAL_APP=${TERMINAL_APP:-/usr/bin/andromeda-terminal}
POINTER=$WT/compositor/build-debug/tests/pointer-client
rm -rf "$OUT"; mkdir -p "$OUT"
trap rm_runtime EXIT
boot_headless 1
H=$RUNTIME/home; mkdir -p "$H/.config/andromeda" "$H/projects/andromeda-desktop-with-a-long-folder-name/src"
printf 'one\ntwo\n' > "$H/notes.txt"
ENV=(env DBUS_SESSION_BUS_ADDRESS="$BUS_ADDRESS" HOME="$H" XDG_DATA_HOME="$H/.local/share" XDG_STATE_HOME="$H/.local/state"
  XDG_CONFIG_HOME="$H/.config" XDG_CACHE_HOME="$H/.cache" WAYLAND_DISPLAY="$RUNTIME/wayland-0" XDG_RUNTIME_DIR="$RUNTIME")
has() { run "$ANDROMEDA" windows --json | jq -e --arg a "$1" '[.. | objects | select(.app_id? == $a)] | length > 0' > /dev/null; }
start() { (cd "$H" && run "${ENV[@]}" SHELL=/bin/bash ANDROMEDA_LOG_LEVEL=debug "$TERMINAL_APP" "$@" >> "$OUT/terminal.log" 2>&1 &)
  wait_for "no Terminal window" has dev.andromeda.Terminal; sleep 2; }
type_line() { run wtype -s 5 "$1" -k Return; sleep "${2:-0.8}"; }
key() { run wtype "$@"; sleep 0.6; }
ptr() { run "$POINTER" 1280 720 "$@" > /dev/null; }
snap() { sleep "${2:-0.8}"; shot "$1"; echo "shot $1" >> "$OUT/result.txt"; }
note() { echo "$*" | tee -a "$OUT/result.txt"; }
copy_in() { printf '%s' "$1" | run "${ENV[@]}" wl-copy; }

case $CASE in
  first)
    start; snap start
    type_line "ls -la /usr/share | head -40"; snap output
    type_line "false"; type_line "cd projects/andromeda-desktop-with-a-long-folder-name/src"; snap failed
    type_line "sleep 30" 1.5; snap running
    key -k F11; snap fullscreen; key -k F11 ;;
  find)
    start; type_line "seq 1 400 | sed 's/^/line /'" 1.5
    key -M ctrl -M shift -k f -m shift -m ctrl; snap find-open
    run wtype -s 20 "line 37"; snap find-query
    key -k Return; snap find-next
    key -M ctrl -k a -m ctrl; run wtype -s 20 "zzzz"; snap find-none
    key -k Escape; snap find-closed ;;
  paste)
    start; copy_in $'echo one\necho two\nrm -rf ./build\n'
    key -M ctrl -M shift -k v -m shift -m ctrl; snap paste-multi
    key -k Escape; snap paste-escaped
    copy_in 'single line'; key -M ctrl -M shift -k v -m shift -m ctrl; snap paste-single ;;
  menu)
    start; type_line "echo see https://example.com/docs and ~/notes.txt and ./notes.txt"
    ptr move 700 400 pause 50 click 273 pause 400; snap menu-blank; key -k Escape
    ptr move 420 92 pause 50 click 273 pause 400; snap menu-link; key -k Escape
    ptr move 420 92 pause 600; snap hover-link
    ptr move 650 92 pause 600; snap hover-path ;;
  close)
    start; type_line "sleep 300" 1.2
    key -M ctrl -M shift -k w -m shift -m ctrl; snap close-running
    key -k Escape; snap close-cancelled
    key -M ctrl -M shift -k t -m shift -m ctrl; type_line "vim -u NONE notes.txt" 1.5; snap vim
    key -M ctrl -M shift -k w -m shift -m ctrl; snap close-vim ;;
  sessions)
    start
    for d in projects projects/andromeda-desktop-with-a-long-folder-name/src /usr/share /etc; do
      key -M ctrl -M shift -k t -m shift -m ctrl; type_line "cd $d" 0.6; done
    type_line "sleep 400" 1; snap five
    key -M ctrl -M shift -k k -m shift -m ctrl; run wtype -s 20 "src"; snap search-sessions
    key -k Escape; snap after-escape
    key -M ctrl -M shift -k p -m shift -m ctrl; snap palette; run wtype -s 20 "split"; snap palette-split
    key -k Escape
    key -M ctrl -M shift -k b -m shift -m ctrl; snap sidebar-hidden
    key -M ctrl -M shift -k b -m shift -m ctrl
    ptr move 140 140 pause 50 click 273 pause 400; snap row-menu; key -k Escape
    for _ in 1 2 3 4 5 6 7; do key -M ctrl -M shift -k t -m shift -m ctrl; done; snap twelve
    key -M ctrl -M shift -k k -m shift -m ctrl; run wtype -s 20 "src"; key -k Return; snap after-enter ;;
  prefs)
    start
    key -M ctrl -k comma -m ctrl; sleep 1.5; snap prefs-open
    run wtype -s 20 "font"; snap prefs-search
    printf 'font_size = "big"\n[colors\n' > "$H/.config/andromeda/terminal.toml"; snap prefs-invalid 2
    key -M ctrl -k w -m ctrl; snap main-invalid 1 ;;
  misc)
    start; type_line "ls /usr/bin | head -30"
    for _ in 1 2 3 4; do key -M ctrl -k equal -m ctrl; done; snap zoom-in
    key -M ctrl -k 0 -m ctrl
    key -M ctrl -M shift -k h -m shift -m ctrl; snap scrollback 1.5; key -k Escape
    key -M ctrl -M shift -k o -m shift -m ctrl; snap browse 1.5; key -k Escape
    key -M ctrl -M shift -k x -m shift -m ctrl; snap copy-last
    note "clipboard after copy-last: $(timeout 3 "${ENV[@]}" wl-paste -n 2>&1 | head -3 | tr '\n' '|')"
    key -M ctrl -M shift -k a -m shift -m ctrl; snap agent 2 ;;
  redo)
    start; read -r WX WY < <(run "$ANDROMEDA" windows --json | jq -r '[.. | objects | select(.app_id? == "dev.andromeda.Terminal")][0] | "\(.x|floor) \(.y|floor)"')
    note "window at $WX $WY"
    type_line "echo see https://example.com/docs and ~/notes.txt"
    type_line "ls /usr/bin | head -5"
    key -M ctrl -M shift -k x -m shift -m ctrl
    note "clipboard after copy-last: $(timeout 3 "${ENV[@]}" wl-paste -n 2>&1 | head -6 | tr '\n' '|')"
    ptr move $((WX + 330)) $((WY + 66)) pause 600; snap hover-link
    ptr click 273 pause 400; snap menu-link; key -k Escape
    ptr move $((WX + 100)) $((WY + 66)) pause 50 click 273 pause 400; snap row-menu; key -k Escape
    ptr move 815 510 pause 400
    key -M ctrl -M shift -k h -m shift -m ctrl; snap scrollback 1.5
    pgrep -x less >/dev/null
    key -k Up; snap scrollback-up
    pgrep -x less >/dev/null || { note "Up closed the pager"; exit 1; }
    key -k Escape; snap scrollback-quit
    if pgrep -x less >/dev/null; then note "Escape did not close the pager"; exit 1; fi
    key -M ctrl -k comma -m ctrl; sleep 1.5; run wtype -s 20 "font"; snap prefs-type ;;
  finish)
    start; type_line "sleep 12; false" 0.5
    key -M ctrl -M shift -k t -m shift -m ctrl; type_line "echo other"
    sleep 14; snap finished-away
    run "$ANDROMEDA" notifications --json > "$OUT/notifications.json" 2>&1 || true
    ptr move 140 82 pause 50 click 272; snap finished-opened ;;
esac
