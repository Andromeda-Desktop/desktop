#!/usr/bin/env bash
set -euo pipefail
# Private render-only fixture. No display/seat/input/session changes.
exe=${1:?exact built fixture}
output=${2:?private output directory}
scale=${3:?1.0 or 1.5}
[[ "$scale" == 1.0 || "$scale" == 1.5 ]] || exit 2
mkdir -p "$output"
[[ -x "$exe" ]]
unset ANDROMEDA_PROFILE ANDROMEDA_FULL_REDRAW NOCTALIA_FULL_REDRAW
unset ANDROMEDA_IMAGE_STATE_PROOF_BASELINE ANDROMEDA_IMAGE_STATE_PROOF_DUMP ANDROMEDA_IMAGE_STATE_PROOF_COUNT ANDROMEDA_IMAGE_STATE_PROOF_SAMPLES ANDROMEDA_IMAGE_STATE_PROOF_SCENE
export ANDROMEDA_IMAGE_STATE_PROOF_SCALE="$scale" MESA_SHADER_CACHE_DISABLE=true
# Same executable, separate processes; each arm has identical 12-frame warm-up.
for arm in base cand cand base; do
  run=$(mktemp -d "$output/${arm}.XXXXXX")
  args=(XDG_CACHE_HOME="$run/cache" ANDROMEDA_IMAGE_STATE_PROOF_SAMPLES="$run/samples.csv")
  [[ "$arm" == base ]] && args+=(ANDROMEDA_IMAGE_STATE_PROOF_BASELINE=1)
  env "${args[@]}" timeout 180s "$exe" >"$run/log.txt" 2>&1 || { cat "$run/log.txt"; exit 1; }
  cat "$run/log.txt"
done
# Pixel and direct draw counts are independent of timing. Compare complete samples, not screenshots.
for arm in base cand; do
  run="$output/check-$arm"
  mkdir -p "$run"
  args=(XDG_CACHE_HOME="$run/cache" ANDROMEDA_IMAGE_STATE_PROOF_COUNT=1 ANDROMEDA_IMAGE_STATE_PROOF_DUMP="$run/frames.raw")
  [[ "$arm" == base ]] && args+=(ANDROMEDA_IMAGE_STATE_PROOF_BASELINE=1)
  env "${args[@]}" timeout 180s "$exe" >"$run/log.txt" 2>&1 || { cat "$run/log.txt"; exit 1; }
  cat "$run/log.txt"
done
expected=99532800 # six scenes, two raw frames each, 1920x1080 RGBA
[[ "$scale" == 1.5 ]] && expected=248832000 # 2880x1800 RGBA
for arm in base cand; do
  test "$(wc -c <"$output/check-$arm/frames.raw")" -eq "$expected"
  sha256sum "$output/check-$arm/frames.raw"
done
cmp "$output/check-base/frames.raw" "$output/check-cand/frames.raw"
echo "PASS complete sampled framebuffer differential"
