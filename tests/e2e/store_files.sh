#!/usr/bin/env bash
# Downloaded .deb, AppImage and Android files in the app store's own window for them, over a stand-in for the store's service
# (store_stub.py), in the real shell at scale 2, with the keyboard alone: one opens, installs, is taken back, installs
# again and starts; a package asks before it removes something and waits for the password; one runs once without an
# install; half a download says so; an Android app asks for droiduin, installs without Cancel once it runs, and one that
# somebody changed gets a second thought. The window is as high as what it says. Shots and logs go to $OUT.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/store-files}
E2E_DIR=$(cd "$(dirname "$0")" && pwd)
source "$E2E_DIR/lib.sh"
STORE=${STORE:-$ROOT/apps/store/build/andromeda-app-store}
[[ -x $STORE ]] || { echo "skip: no $STORE"; exit 77; }
STUB=$RUNTIME/store
H=$RUNTIME/home
mkdir -p "$STUB/applications" "$RUNTIME/dbus-services" "$H/.local/share" "$H/Downloads"
ln -s "$STUB/applications" "$H/.local/share/applications"
printf '[Desktop Entry]\nType=Application\nName=App Store\nExec=true\n' > "$STUB/applications/dev.andromeda.AppStore.desktop"
touch "$H/Downloads/"{Keys-2.7.AppImage,remote.deb,Sketch.AppImage,half.deb,recipes.apk,changed.apk,phone.xapk,odd.apk}
cat > "$STUB/files.json" <<'JSON'
{
  "Keys-2.7.AppImage": {"kind": "appimage", "size": 41000000, "name": "KeePassXC", "summary": "Keep your passwords in one safe",
    "version": "2.7.9", "maker": "KeePassXC Team", "stamp": "a1", "fits": "", "store": "org.keepassxc.KeePassXC",
    "store-version": "3.2.1", "store-relation": "newer", "store-here": false, "host": "github.com"},
  "remote.deb": {"kind": "deb", "size": 26000000, "name": "Remote Help", "summary": "Help somebody from far away", "version": "1:2.0-1",
    "maker": "Remote Help Ltd.", "package": "remote-help", "stamp": "b1", "fits": "", "adds": ["libremote1", "libhelp2"], "renews": [],
    "removes": ["Old Helper"], "missing": [], "download": 5300000, "accept": ["remove old-helper"], "system": "Ubuntu"},
  "Sketch.AppImage": {"kind": "appimage", "size": 88000000, "name": "Sketch", "version": "4.0", "stamp": "c1", "fits": ""},
  "half.deb": {"kind": "deb", "size": 62000000, "whole": 108000000, "cut": true, "name": "Half", "stamp": "d1"},
  "recipes.apk": {"kind": "apk", "size": 31000000, "name": "recipes", "stamp": "e1", "fits": "runner", "host": "github.com"},
  "changed.apk": {"kind": "apk", "size": 24000000, "name": "Field Notes", "version": "3.1", "package": "org.example.notes", "stamp": "f1",
    "fits": "", "accept": ["unsigned", "other-maker"], "signature": "broken", "other-maker": true, "guarded": true, "here": "3.0-beta",
    "here-id": "apk/org.example.notes", "here-launch": "droiduin-org.example.notes", "relation": "newer"},
  "phone.xapk": {"kind": "apk", "size": 90000000, "name": "Bus Times", "version": "8.0", "package": "org.example.bus", "stamp": "g1",
    "fits": "phone", "why": "only for arm64-v8a"},
  "odd.apk": {"kind": "apk", "size": 90000, "name": "odd", "stamp": "h1", "fits": "refused",
    "why": "a split APK without its base APK"}
}
JSON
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

export STORE STUB H
with_noctalia '
  WAIT_S=5
  fail() { echo "FAIL: $*" >&2; exit 1; }
  size() { "$ANDROMEDA" windows --json | jq -r "[.. | objects | select(.app_id? == \"dev.andromeda.AppStore\")][0] | [.w, .h] | map(floor) | @tsv"; }
  height() { size | cut -f 2; }
  called() { grep -qx "$1" "$STUB/calls" 2> /dev/null; }
  shot() { sleep 0.7; settle_shell; grim "$OUT/$1.png"; }
  keys() { for key; do wtype -k "$key"; sleep 0.15; done; }
  open_file() {
    HOME="$H" XDG_CONFIG_HOME="$H/.config" LC_ALL=C.UTF-8 ANDROMEDA_LOG_LEVEL=debug "$STORE" "$H/Downloads/$1" > "$OUT/$1.log" 2>&1 &
    app=$!
    wait_for "$1 drew no first frame" grep -q "first frame" "$OUT/$1.log"
    sleep 0.5
  }
  ended() { ! kill -0 "$app" 2> /dev/null; }
  "$ANDROMEDA" msg config-reload > /dev/null
  scale_is_2() { "$ANDROMEDA" outputs --json | jq -e ".[0].scale == 2" > /dev/null; }
  wait_for "the output did not take scale 2" scale_is_2
  "$NOCTALIA" msg config-set dock.enabled false > /dev/null || true
  "$NOCTALIA" msg theme-mode-set light > /dev/null
  wtype -s 3600000 &

  # Both ways in: the store is the first button, the file the second.
  open_file Keys-2.7.AppImage
  shot choice-light
  read -r width before <<< "$(size)"
  [[ $width == 544 ]] || fail "the window is $width wide"
  keys Tab Tab Return
  wait_for "the file did not go to the store" called "InstallFile Keys-2.7.AppImage a1"
  shot installing-light
  (($(height) < before)) || fail "the window kept its height of $before"
  keys Tab Return
  wait_for "Cancel did not reach the store" called "Cancel 1"
  back() { [[ $(height) == "$before" ]]; }
  wait_for "a cancelled install did not bring the choice back" back
  touch "$STUB/go"
  keys Tab Tab Return
  installed() { [[ -f $STUB/applications/keepassxc.desktop ]]; }
  wait_for "the app is not in the launcher" installed
  shot installed-light
  keys Tab Tab Return
  wait_for "Open did not start the app" grep -qx keepassxc "$STUB/started"
  wait_for "the window stayed after Open" ended

  # A package names what it would remove, and the button says so to the service.
  open_file remote.deb
  shot removes-light
  # Show, then the button.
  keys Tab Return
  shot parts-light
  keys Tab Return
  wait_for "the answer did not go along" called "InstallFile remote.deb b1 remove old-helper"
  shot password-light
  # The next install waits for this one.
  touch "$STUB/password"
  installed() { [[ -f $STUB/applications/remote-help.desktop ]]; }
  wait_for "the package did not go in after the password" installed
  kill "$app"; wait "$app" 2> /dev/null || true

  "$NOCTALIA" msg theme-mode-set dark > /dev/null
  open_file half.deb
  shot half-dark
  kill "$app"; wait "$app" 2> /dev/null || true

  open_file Sketch.AppImage
  shot only-file-dark
  keys Tab Return
  wait_for "Open once did not reach the store" called "OpenOnce Sketch.AppImage c1"
  wait_for "the window stayed after Open once" ended

  # Without droiduin the window says so, and looks again once it is there.
  rm -f "$STUB/go"
  open_file recipes.apk
  shot android-missing-dark
  sed -i "s|\"name\": \"recipes\", \"stamp\": \"e1\", \"fits\": \"runner\"|\"name\": \"Recipes\", \"version\": \"5.2-beta\", \"summary\": \"\", \"stamp\": \"e2\", \"fits\": \"\"|" "$STUB/files.json"
  keys Tab Tab Return
  sleep 0.5
  shot android-dark
  keys Tab Return
  wait_for "the Android app did not go to the store" called "InstallFile recipes.apk e2"
  shot android-installing-dark
  # It runs, so there is nothing to press.
  keys Tab Return
  [[ $(grep -c "^Cancel " "$STUB/calls") == 1 ]] || fail "a running install of an Android app was cancelled"
  touch "$STUB/go"
  installed() { [[ -f $STUB/applications/recipes.desktop ]]; }
  wait_for "the Android app is not in the launcher" installed
  shot android-installed-dark
  keys Tab Tab Return
  wait_for "Open did not start the Android app" grep -qx recipes "$STUB/started"
  wait_for "the window stayed after Open" ended

  "$NOCTALIA" msg theme-mode-set light > /dev/null
  for file in phone.xapk odd.apk; do
    open_file "$file"
    shot "android-${file%.*}-light"
    kill "$app"; wait "$app" 2> /dev/null || true
  done
  # The Trash comes first, then the install, which names what was agreed to.
  open_file changed.apk
  shot android-changed-light
  keys Tab Tab Return
  wait_for "the answers did not go along" called "InstallFile changed.apk f1 unsigned other-maker"
  kill "$app"; wait "$app" 2> /dev/null || true
'
echo "PASS; artifacts: $OUT"
