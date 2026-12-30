#!/usr/bin/env bash
# Picking wallpapers from anywhere, for the desktop and for the lock screen.
# Fails when:
#   - "Add Pictures…" does not keep a copy of the picture and set it, or needs the original afterwards,
#   - "Choose Folder…" does not change the folder that is listed,
#   - Andromeda's own wallpaper cannot be picked again once another one is set,
#   - with "Lock Screen" chosen, a pick or a folder changes the desktop's, or "Same as Desktop" does not end it.
# Writes the logs and 1-added.png, 2-andromeda.png, 3-lock.png to $OUT (default ./artifacts/wallpaper-pick).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/wallpaper-pick}
source "$(dirname "$0")/lib.sh"
mkdir -p "$OUT" "$RUNTIME/usb" "$RUNTIME/walls" "$RUNTIME/home/Pictures"
for name in usb/sea walls/hill walls/wood; do
  magick -size 640x400 "gradient:$([[ $name == usb/sea ]] && echo '#0b3954-#bfd7ea' || echo '#3a5a40-#dad7cd')" "$RUNTIME/$name.png"
done
boot_headless 1
install_wallpaper_app
export BEFORE_NOCTALIA='start_a11y_bus; python3 -I "$A11Y_DIR/mock_save_portal.py" "$RUNTIME/walls" "$RUNTIME/usb/sea.png" > "$OUT/portal.log" 2>&1 &'

with_noctalia '
  fail() { echo "FAIL: $*" >&2; grim "$OUT/fail.png" 2> /dev/null || true; exit 1; }
  app() { A11Y_APP=andromeda-wallpaper press "$1"; settle_wallpaper; }
  tile() { A11Y_ROLE="list item" app "$1"; }
  # set_to KEY VALUE: a key of the saved settings; VALUE "" also when it is not there.
  saved() {
    python3 -I - "$RUNTIME/home" "$1" "$2" <<"PY"
import pathlib, sys, tomllib
home, key, value = sys.argv[1:]
data = {}
for file in pathlib.Path(home).rglob("overrides.toml"):
    data = tomllib.loads(file.read_text())
for part in key.split("."):
    data = data.get(part, {}) if isinstance(data, dict) else {}
sys.exit(0 if (data or "") == value else 1)
PY
  }
  set_to() { poll_for 5 saved "$1" "$2" || { find "$RUNTIME/home" -name overrides.toml -exec cat {} + >&2; fail "$3"; }; }
  kept=$RUNTIME/home/.local/share/backgrounds/sea.png

  "$NOCTALIA" msg panel-open wallpaper > /dev/null
  app "Add Pictures…"
  set_to wallpaper.default.path "$kept" "the added picture is not the wallpaper"
  rm "$RUNTIME/usb/sea.png"
  [[ -s $kept ]] || fail "no copy of the added picture"
  stable_grim "$OUT/1-added.png"

  app "Choose Folder…"
  set_to wallpaper.directory "$RUNTIME/walls" "the chosen folder is not the wallpaper folder"
  tile hill.png
  set_to wallpaper.default.path "$RUNTIME/walls/hill.png" "a picture of the chosen folder was not set"

  tile Andromeda
  poll_for 5 grep -qs "andromeda-wallpaper.png" $(find "$RUNTIME/home" -name overrides.toml) || fail "Andromeda own wallpaper was not set"
  stable_grim "$OUT/2-andromeda.png"

  app "Lock Screen"
  app "Choose Folder…"
  # The same folder as the desktop: nothing of its own is written down.
  set_to lockscreen.wallpaper_directory "" "the lock screen keeps the desktop folder as its own"
  tile wood.png
  set_to lockscreen.wallpaper "$RUNTIME/walls/wood.png" "the lock screen picture was not set"
  saved wallpaper.default.path "$RUNTIME/walls/wood.png" && fail "the lock screen pick changed the desktop"
  stable_grim "$OUT/3-lock.png"
  app "Same as Desktop"
  set_to lockscreen.wallpaper "" "Same as Desktop did not end the lock screen picture"
  echo PASS
'
