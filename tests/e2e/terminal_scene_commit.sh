#!/usr/bin/env bash
# Run from a checkout with built Andromeda and Terminal. Check the actual Wayland
# transactions rather than sampling screenshots, which can miss a one-frame flash.
set -euo pipefail

verify() {
  python3 -I - "$@" 3<&0 <<'PY'
import re
import sys

path = "/dev/fd/3" if sys.argv[1] == "-" else sys.argv[1]
start = int(sys.argv[2]) if len(sys.argv) == 3 else 0
lines = open(path, encoding="utf-8", errors="replace").read().splitlines()

role_pattern = re.compile(
    r"\.get_subsurface\(new id wl_subsurface[@#](\d+), wl_surface[@#](\d+), wl_surface[@#](\d+)\)"
)
below = set(re.findall(r"wl_subsurface[@#](\d+)\.place_below\(wl_surface[@#](\d+)\)", "\n".join(lines)))
roles = [m.groups() for line in lines if (m := role_pattern.search(line)) and (m[1], m[3]) in below]
if len(roles) != 1:
    sys.exit(f"expected one below-parent scene layer, found {len(roles)}")
role, child, parent = roles[0]

def requests(object_type, object_id, method):
    pattern = re.compile(rf"\b{object_type}[@#]{object_id}\.{method}\(")
    return [i for i, line in enumerate(lines) if pattern.search(line)]

def buffer_commits(surface):
    pending_buffer = False
    pattern = re.compile(rf"\bwl_surface[@#]{surface}\.(attach|commit)\((.*)")
    for i, line in enumerate(lines):
        match = pattern.search(line)
        if not match:
            continue
        if match[1] == "attach":
            pending_buffer = match[2].startswith(("wl_buffer@", "wl_buffer#"))
        elif pending_buffer:
            yield i
            pending_buffer = False

sync = next((i for i in requests("wl_subsurface", role, "set_sync") if i >= start), None)
if sync is None:
    sys.exit("scene layer was not synchronized with its parent")
child_commit = next((i for i in buffer_commits(child) if i > sync), None)
parent_after = start if start == 0 else sync
parent_commit = next((i for i in buffer_commits(parent) if i >= parent_after), None)
if child_commit is None or parent_commit is None or not sync < child_commit < parent_commit:
    sys.exit("scene did not submit its matching buffer before the parent buffer")
if any(child_commit < i < parent_commit for i in requests("wl_surface", parent, "commit")):
    sys.exit("a state-only parent commit latched the scene before the matching parent buffer")
desync = next((i for i in requests("wl_subsurface", role, "set_desync") if i > sync), None)
if desync is None or desync < parent_commit:
    sys.exit("scene did not return to independent updates after the parent commit")
PY
}

# Also allow the ordering predicate to be tested on an existing trace without a compositor.
if [[ ${1:-} == --verify ]]; then
  shift
  verify "$@"
  exit
fi

OUT=${OUT:-$(pwd)/artifacts/terminal-scene-commit}
source "$(dirname "$0")/lib.sh"
TERMINAL_APP=${TERMINAL_APP:-$ROOT/apps/terminal/build/andromeda-terminal}
fail() { echo "FAIL: $*" >&2; exit 1; }
[[ -x $TERMINAL_APP ]] || fail "build Terminal first (or set TERMINAL_APP)"
boot_headless 1
cat >> "$RUNTIME/andromeda.toml" <<'TOML'

[[window_rule]]
match.app_id = "^dev.andromeda.Terminal$"
default_floating = true
default_floating_size_px = { width = 760, height = 480 }
TOML
run "$ANDROMEDA" msg config-reload > /dev/null

theme=$RUNTIME/home/.local/share/andromeda/themes/scene-commit
mkdir -p "$theme"
cat > "$theme/theme.toml" <<'TOML'
name = "Scene commit test"
[light]
surface = "#eeeeee"
text = "#111111"
accent = "#2050a0"
[dark]
surface = "#202020"
text = "#eeeeee"
accent = "#6060ff"
TOML
cat > "$theme/scene.glsl" <<'GLSL'
vec4 scene(vec2 uv) { return vec4(0.7, 0.1, 0.3, 1.0); }
GLSL
cat > "$RUNTIME/home/.config/andromeda/terminal.toml" <<'TOML'
[appearance]
theme = "scene-commit"
[sessions]
restore = false
TOML

launch() {
  spawn env DBUS_SESSION_BUS_ADDRESS="$BUS_ADDRESS" ANDROMEDA_LOG_LEVEL=debug WAYLAND_DEBUG=client \
    ANDROMEDA_PTYD_SOCKET="$RUNTIME/no-ptyd.sock" "$TERMINAL_APP" -e /bin/sleep 120 > "$1" 2>&1
}
win_width() {
  run "$ANDROMEDA" windows --json | jq -er '
    [.. | objects | select(.app_id? == "dev.andromeda.Terminal")][0].w | select(. > 0)'
}
cache_ready() {
  [[ -d $RUNTIME/home/.cache/andromeda/scene-tint ]] &&
    find "$RUNTIME/home/.cache/andromeda/scene-tint" -type f -size +0c -print -quit | grep -q .
}
launch "$OUT/prime.log"
prime=$!
wait_for "the scene never populated the tint cache" cache_ready
kill "$prime"
wait "$prime" || true
window_gone() { ! win_width > /dev/null; }
wait_for "the old Terminal window did not close" window_gone

log=$OUT/terminal.wayland.log
launch "$log"
wait_for "no first Terminal frame" grep -q "window first frame" "$log"
grep -q "scene text tint .* from the cache" "$log" || fail "launch did not exercise the cached-tint cold process"
verify_ready() { verify "$@" >/dev/null 2>&1; }
poll_for 5 verify_ready "$log" || verify "$log"

before=$(win_width)
cut=$(wc -l < "$log")
run "$ANDROMEDA" msg "window-modify-width-right:+0.12" > /dev/null
width_changed() { local now; now=$(win_width) && [[ $now -ne $before ]]; }
wait_for "the compositor did not resize Terminal" width_changed
poll_for 5 verify_ready "$log" "$cut" || verify "$log" "$cut"
echo "PASS: cold and resized scene buffers committed with their parent; trace: $log"
