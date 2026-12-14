#!/usr/bin/env bash
set -euo pipefail
tools/build-libghostty.sh
tools/build.sh meson setup --buildtype=debug -Dtests=enabled --force-fallback-for=wlroots-0.20,libliftoff -Dwlroots:libliftoff=enabled -Dlibliftoff:default_library=static -Dlibliftoff:werror=false compositor/build-debug compositor
tools/build.sh ninja -j4 -C compositor/build-debug andromeda tests/pointer-client
tools/build.sh meson setup --prefix=/usr apps/files/build apps/files
export ANDROMEDA=/src/compositor/build-debug/andromeda
export FILES=/src/apps/files/build/andromeda-files
mkdir -p artifacts/toolbar-probe
baseline=$(mktemp)
cp libdesk-ui/src/ui/files/file_browser.cpp "$baseline"
rc=0
for version in before after; do
  cp "$baseline" libdesk-ui/src/ui/files/file_browser.cpp
  if [[ $version = after ]]; then
    git apply tests/e2e/probe-toolbar.patch
  fi
  python3 tests/e2e/toolbar-trace.py
  tools/build.sh ninja -j4 -C apps/files/build andromeda-files
  for scale in 1 1.5; do
    OUT="/src/artifacts/toolbar-probe/$version-$scale" SCALE="$scale" timeout 110 bash tests/e2e/toolbar-probe.sh || rc=1
  done
done
python3 tests/e2e/toolbar-report.py artifacts/toolbar-probe || rc=1
exit "$rc"
