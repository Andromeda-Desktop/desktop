set -euo pipefail
export CFLAGS=-g0 CXXFLAGS='-g0 -ffunction-sections -fdata-sections' CXX_LD=mold CC_LD=mold
run(){ tools/build.sh "$@"; }
compile(){
  local targets
  targets=$(run ninja -C "$1" -t targets all | cut -d: -f1 | grep -E "($2)\.cpp\.o$" | sort -u)
  echo "$targets"
  for obj in ${2//|/ }; do [[ "$targets" == *"$obj.cpp.o"* ]] || exit 1; done
  run ninja -j3 -C "$1" $targets
}
client(){
  run meson setup /tmp/desk libdesk-app --prefix=/usr
  compile /tmp/desk 'window_header_test|app_window|split_view|dsk_surface_client|toplevel_surface|wayland_connection'
  g++ $(find /tmp/desk -name '*window_header_test.cpp.o' -print -quit) -o /tmp/header
  /tmp/header
  echo 'PASS: window_header'
  wayland-scanner client-header protocol/dsk-surface-v1.xml /tmp/dsk-surface-v1-client-protocol.h
  wayland-scanner server-header protocol/dsk-surface-v1.xml /tmp/dsk-surface-v1-server-protocol.h
  wayland-scanner private-code protocol/dsk-surface-v1.xml /tmp/dsk.c
  gcc -c /tmp/dsk.c -o /tmp/dsk.o
  g++ -std=c++23 -Ilibdesk-ui/src -I/tmp -Wl,--gc-sections .github/frame-probe.cpp $(find /tmp/desk -name '*dsk_surface_client.cpp.o' -print -quit) /tmp/dsk.o -lwayland-server -lwayland-client -pthread -o /tmp/frame-check
  timeout 20s /tmp/frame-check
}
server(){
  run meson setup compositor/build-debug compositor --prefix=/usr -Dtests=enabled -Dtest_ipc=enabled --force-fallback-for=wlroots-0.20,libliftoff -Dwlroots:libliftoff=enabled -Dlibliftoff:default_library=static -Dlibliftoff:werror=false
  compile compositor/build-debug 'server_dsk_surface|view_decoration|view_view_chrome|view_view_rules|view_view_lifecycle'
  run ninja -j3 -C compositor/build-debug tests/border-ring-test
  run meson test -C compositor/build-debug --no-rebuild -v border-ring
  test -c /dev/udmabuf || { echo 'No headless allocator'; exit 1; }
  run ninja -C compositor/build-debug -j4 andromeda tests/pointer-client tests/global-client tests/background-client tests/layer-client tests/subsurface-client
  cd compositor
  bash tests/harness/check.sh build-debug/andromeda render/card_frame protocol/dsk_surface -j1 -v
}
"$1"
