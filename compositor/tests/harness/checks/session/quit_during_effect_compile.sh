#!/usr/bin/env bash
# The session ends while a reload waits for the render thread to compile an effect: the compositor still leaves, cleanly
# and soon after the stuck submit returns. It runs in the instance the harness booted, whose exit status check.sh judges.
set -euo pipefail

cat > "${ANDROMEDA_CONFIG%/*}/late.glsl" <<'GLSL'
vec4 animation(vec2 uv) { return andromeda_sample(uv); }
GLSL
"$ANDROMEDA" stall-submit 1500 > /dev/null
FILL_COLOR=0xFFFF0000 "$ANDROMEDA_UNMAP_CLIENT" late 400 240 > "$ANDROMEDA_RUNTIME_DIR/client.log" 2>&1 &
for _ in $(seq 40); do
  "$ANDROMEDA" windows --json | jq -e 'length > 0' > /dev/null && break
  sleep 0.05
done
cat >> "$ANDROMEDA_CONFIG" <<'CONF'

[effects.preset.late]
kind = "animation"
shader = "late.glsl"
[animation.windows_in]
effect = "late"
CONF
pid=$(pgrep -f -- "$(readlink -f "$ANDROMEDA").*$ANDROMEDA_CONFIG" | head -n 1)
[[ -n $pid ]] || { echo "the compositor's process was not found"; exit 1; }
"$ANDROMEDA" msg config-reload > /dev/null
"$ANDROMEDA" msg session-quit:skip-confirmation > /dev/null 2>&1 || true
for _ in $(seq 200); do
  kill -0 "$pid" 2> /dev/null || { echo "the compositor left while an effect waited to compile"; exit 0; }
  sleep 0.05
done
echo "the compositor did not leave within 10 s"
kill -KILL "$pid"
exit 1
