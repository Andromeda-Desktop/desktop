#!/usr/bin/env bash
set -euo pipefail
tools/build-libghostty.sh
tools/build.sh meson setup --buildtype=debug -Dtests=enabled --force-fallback-for=wlroots-0.20,libliftoff -Dwlroots:libliftoff=enabled -Dlibliftoff:default_library=static -Dlibliftoff:werror=false compositor/build-debug compositor
tools/build.sh ninja -j4 -C compositor/build-debug andromeda tests/pointer-client
tools/build.sh meson setup --prefix=/usr apps/files/build apps/files
export ANDROMEDA=/src/compositor/build-debug/andromeda
export FILES=/src/apps/files/build/andromeda-files

tools/build.sh meson setup --prefix=/usr andromeda-preview/build andromeda-preview
export PREVIEW=/src/andromeda-preview/build/andromeda-preview
export HELPER=/src/andromeda-preview/build/andromeda-preview-helper
OUT=/src/artifacts/quick-look/fullscreen
mkdir -p "$OUT"
export OUT CASE=navigation
tools/build.sh ninja -j4 -C andromeda-preview/build andromeda-preview andromeda-preview-helper
tools/build.sh ninja -j4 -C apps/files/build andromeda-files
timeout 200 bash tests/e2e/quick-look-probe.sh
