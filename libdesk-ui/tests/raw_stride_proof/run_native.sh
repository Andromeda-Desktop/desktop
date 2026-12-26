#!/usr/bin/env bash
set -euo pipefail
repo=${1:?checked out exact review commit}
output=${2:?private output directory}
mode=${3:-parity}
[[ "$mode" == parity || "$mode" == timing ]] || exit 2
src="$repo/libdesk-ui/tests/raw_stride_proof"
mkdir -p "$output/cache"
# Exact production core headers, test-only candidate/control copies, native system EGL/GLES.
# Synthetic logger sink in proof.cpp; no local user data.
timeout 90s g++ -std=c++23 -O2 -Wall -Wextra -Werror -I"$src" -I"$repo/libdesk-ui/src" \
  "$src/proof.cpp" "$src/render/backend/gles_texture_manager.cpp" \
  "$src/render/backend/baseline_gles_texture_manager.cpp" \
  -o "$output/raw_stride_proof" $(pkg-config --cflags --libs egl glesv2)
unset ANDROMEDA_RAW_MANAGER_TIMING_ONLY ANDROMEDA_RAW_MANAGER_TIMING
export ANDROMEDA_RAW_MANAGER_REQUIRE_HD520=1 MESA_SHADER_CACHE_DISABLE=true XDG_CACHE_HOME="$output/cache"
if [[ "$mode" == timing ]]; then
  export ANDROMEDA_RAW_MANAGER_TIMING_ONLY=1
fi
timeout 180s "$output/raw_stride_proof" | tee "$output/$mode.txt"
