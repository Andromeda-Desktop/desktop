#!/usr/bin/env bash
# An add-on that keeps a core busy by itself is slowed down, and one beside it is not. Fails when:
#   - the wasteful one uses more than 2 % of a core after its free burst,
#   - the cheap one, an update each 500 ms, misses more than a few of its updates,
#   - no notice tells of the wasteful one within 90 s.
# A count of updates of a known cost, so the speed of the machine does not matter. Takes 80 s: the notice comes only
# after a minute. Logs go to $OUT (default ./artifacts/addon-limit).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/addon-limit}
source "$(dirname "$0")/lib.sh"
rm -rf "$OUT"
boot_headless 1

PLUGIN=$RUNTIME/home/.local/share/andromeda/shell/plugins/limit
mkdir -p "$PLUGIN"
cat > "$PLUGIN/plugin.toml" << 'TOML'
id         = "e2e/limit"
name       = "Limit"
version    = "1.0.0"
plugin_api = 11
author     = "e2e"

[[service]]
id    = "wasteful"
entry = "wasteful.luau"

[[service]]
id    = "cheap"
entry = "cheap.luau"
TOML
cat > "$PLUGIN/wasteful.luau" << 'LUAU'
noctalia.setUpdateInterval(16)
-- Numbered: the log writes a line that repeats once.
local n = 0
function update()
  local start = os.clock()
  while os.clock() - start < 0.015 do end
  n += 1
  noctalia.log("wasteful update " .. n)
end
LUAU
cat > "$PLUGIN/cheap.luau" << 'LUAU'
noctalia.setUpdateInterval(500)
local n = 0
function update()
  n += 1
  noctalia.log("cheap update " .. n)
end
LUAU
sed -i '0,/^\[plugins\]$/s//[plugins]\nenabled = ["e2e\/limit"]/' "$RUNTIME/home/.config/andromeda/shell/config.toml"

with_noctalia '
  updates() { grep -c "$1 update" "$OUT/noctalia.log" || true; }
  told() { grep -q "limit:wasteful.* now updates less often" "$OUT/noctalia.log"; }
  sleep 5
  wasteful=$(updates wasteful) cheap=$(updates cheap)
  ((wasteful > 20)) || { echo "FAIL: the wasteful add-on has no free burst, $wasteful updates" >&2; exit 1; }
  ! told || { echo "FAIL: a notice for a short burst" >&2; exit 1; }
  sleep 30
  wasteful=$(($(updates wasteful) - wasteful)) cheap=$(($(updates cheap) - cheap))
  echo "in 30 s: wasteful $wasteful updates of 15 ms, cheap $cheap updates"
  ((wasteful <= 40)) || { echo "FAIL: the wasteful add-on is not held to its share" >&2; exit 1; }
  ((wasteful > 0)) || { echo "FAIL: the wasteful add-on stands still" >&2; exit 1; }
  ((cheap >= 50)) || { echo "FAIL: the cheap add-on is slowed down too" >&2; exit 1; }
  for ((i = 0; i < 55; i++)); do ! told || break; sleep 1; done
  told || { echo "FAIL: no notice of the wasteful add-on" >&2; exit 1; }
  ! grep -q "limit:cheap.* now updates less often" "$OUT/noctalia.log" || { echo "FAIL: a notice of the cheap add-on" >&2; exit 1; }
  settle_shell
  grim "$OUT/notice.png"
'
echo "addon_limit: OK"
