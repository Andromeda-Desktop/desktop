#!/usr/bin/env bash
# Privileged globals go only to trusted binaries (installed table or --trust-binary): a copy of global-client outside the
# trusted paths sees none of them but keeps every ordinary global, and the trusted binary sees them on each new connection.
# The data-control managers are no longer among them (rule CB1 gates their requests).
set -euo pipefail

readonly GLOBAL_CLIENT="${ANDROMEDA_GLOBAL_CLIENT:-./build-debug/tests/global-client}"
# Outside the runtime dir: headless starts trust binaries there (tests/headless.sh --trust-binary "$runtime/").
UNTRUSTED_DIR=$(mktemp -d /tmp/untrusted.XXXXXX)
trap 'rm -rf "$UNTRUSTED_DIR"' EXIT
readonly UNTRUSTED="$UNTRUSTED_DIR/untrusted-global-client"
cp "$GLOBAL_CLIENT" "$UNTRUSTED"

for global in dsk_shell_v1 zwlr_screencopy_manager_v1 zwp_virtual_keyboard_manager_v1 \
  ext_foreign_toplevel_list_v1 dsk_output_manager_v1; do
  "$UNTRUSTED" "$global" absent
  "$GLOBAL_CLIENT" "$global" present
  "$GLOBAL_CLIENT" "$global" present
done
# In mounts of its own a program chooses what lies at a trusted path: another file there is not the trusted binary, and
# the binary itself still is.
for own in "unshare -Urm" "unshare -m"; do
  $own true 2> /dev/null || continue
  $own sh -c 'mount --bind "$1" "$2" && exec "$2" dsk_shell_v1 absent' _ "$UNTRUSTED" "$(realpath "$GLOBAL_CLIENT")"
  $own "$GLOBAL_CLIENT" dsk_shell_v1 present
  break
done
# The clipboard managers are shown to every client; protocol/data_control_gate decides each request by focus.
for global in ext_data_control_manager_v1 zwlr_data_control_manager_v1; do
  "$UNTRUSTED" "$global" present
  "$GLOBAL_CLIENT" "$global" present
done
"$UNTRUSTED" wl_compositor present
"$UNTRUSTED" xdg_wm_base present
