#!/usr/bin/env bash
# Where an app comes from, in the app store's window, end to end over a stand-in for the store's service (store_stub.py),
# in the real shell at scale 2: the distribution's packages and the Snap Store beside Flathub, what the page says of each,
# an install that waits for the password, and the app in the list of your apps. Shots and logs go to $OUT.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/store-places}
E2E_DIR=$(cd "$(dirname "$0")" && pwd)
source "$E2E_DIR/lib.sh"
STORE=${STORE:-$ROOT/apps/store/build/andromeda-app-store}
POINTER=$ROOT/compositor/build-debug/tests/pointer-client
[[ -x $STORE ]] || { echo "skip: no $STORE"; exit 77; }
STUB=$RUNTIME/store
H=$RUNTIME/home
mkdir -p "$STUB/applications" "$RUNTIME/dbus-services" "$H/.local/share"
ln -s "$STUB/applications" "$H/.local/share/applications"
echo 'Arch Linux' > "$STUB/places"
sed "s|</busconfig>|<servicedir>$RUNTIME/dbus-services</servicedir></busconfig>|" \
  "$E2E_DIR/private-bus.conf" > "$RUNTIME/activation-bus.conf"
cat > "$RUNTIME/dbus-services/org.andromeda.Store1.service" <<SERVICE
[D-BUS Service]
Name=org.andromeda.Store1
Exec=/usr/bin/python3 -I "$E2E_DIR/store_stub.py" "$STUB"
SERVICE
PRIVATE_BUS_CONFIG="$RUNTIME/activation-bus.conf" boot_headless 1
printf '\n[output.HEADLESS-1]\nmode = "2880x1800@60"\nscale = 2\n' >> "$RUNTIME/andromeda.toml"
# The places this script clicks and measures are those of interface size 1, not of the default (1.1).
printf '\n[accessibility]\nui_scale = 1.0\n' >> "$H/.config/andromeda/shell/config.toml"

export STORE POINTER STUB H
with_noctalia '
  WAIT_S=5
  fail() { echo "FAIL: $*" >&2; exit 1; }
  store() { HOME="$H" XDG_CONFIG_HOME="$H/.config" LC_ALL=C.UTF-8 ANDROMEDA_LOG_LEVEL=debug "$STORE" "$@"; }
  window() { "$ANDROMEDA" windows --json | jq -c "[.. | objects | select(.app_id? == \"dev.andromeda.AppStore\")][0] // empty"; }
  # A click at a point of the window; negative x counts from its right edge.
  click() {
    local x y w
    read -r x y w <<< "$(window | jq -r "[.x, .y, .w] | map(floor) | @tsv")"
    "$POINTER" 1440 900 move $((x + ($1 < 0 ? w : 0) + $1)) $((y + $2)) click 272 > /dev/null
  }
  called() { grep -qx "$1" "$STUB/calls" 2> /dev/null; }
  shot() { sleep 0.7; settle_shell; grim "$OUT/$1.png"; }
  "$ANDROMEDA" msg config-reload > /dev/null
  scale_is_2() { "$ANDROMEDA" outputs --json | jq -e ".[0].scale == 2" > /dev/null; }
  wait_for "the output did not take scale 2" scale_is_2
  "$NOCTALIA" msg config-set dock.enabled false > /dev/null || true
  "$NOCTALIA" msg theme-mode-set light > /dev/null

  store appstream:org.gimp.GIMP > "$OUT/store.log" 2>&1 &
  app=$!
  wait_for "the store drew no first frame" grep -q "first frame" "$OUT/store.log"
  wait_for "the store did not follow the light scheme" grep -q "scheme light" "$OUT/store.log"
  shot flathub-light
  grep -q "^SnapOffer" "$STUB/calls" 2> /dev/null && fail "the Snap Store was asked although nobody wanted to see it"
  click -95 200
  wait_for "the Snap Store was not asked" called "SnapOffer org.gimp.GIMP"
  shot places-light
  click -425 361
  shot package-light
  click -116 92
  wait_for "the package was not asked for" called "InstallFrom org.gimp.GIMP system"
  shot password-light
  touch "$STUB/password" "$STUB/go"
  wait_for "the package did not arrive" test -e "$STUB/applications/org.gimp.GIMP.desktop"
  shot installed-light
  click 60 401
  shot your-apps-light
  "$NOCTALIA" msg theme-mode-set dark > /dev/null
  wait_for "the store did not follow the dark scheme" grep -q "scheme dark" "$OUT/store.log"
  store appstream:org.videolan.VLC > /dev/null 2>&1 || fail "a second start did not hand its address over"
  store appstream:org.kde.kdenlive > /dev/null 2>&1 || fail "a third start did not hand its address over"
  shot kdenlive-dark
  click -95 200
  shot places-dark
  kill -0 "$app" || fail "the store ended by itself"
  kill "$app"; wait "$app" 2> /dev/null || true
'
echo "PASS; artifacts: $OUT"
