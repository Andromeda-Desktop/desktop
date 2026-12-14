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
rc=0
for spec in 105:navigation 112:cards; do
  n=${spec%:*}
  git apply "tests/e2e/probe-$n.patch"
  CASE=${spec#*:}
  tools/build.sh ninja -j4 -C andromeda-preview/build andromeda-preview andromeda-preview-helper
  tools/build.sh ninja -j4 -C apps/files/build andromeda-files
  OUT="/src/artifacts/quick-look/$n" CASE="$CASE" timeout 140 bash tests/e2e/quick-look-probe.sh || rc=1
  git apply -R "tests/e2e/probe-$n.patch"
  for p in artifacts/quick-look/"$n"/*.png; do
    shopt -s nullglob
    test -f "$p" || continue
    echo "BEGIN_FRAME $p"
    base64 -w 1024 "$p"
    echo "END_FRAME"
  done
  for l in artifacts/quick-look/"$n"/*.log; do echo "$l"; tail -n 30 "$l"; done
done
exit "$rc"
