#!/usr/bin/env bash
# Wallpaper window (.agent/DESIGN.md "Wallpaper panel v2"): the window opens on a folder of eight wallpapers in light
# and dark (shots for the design check), a search with no match shows the "No Results" state, Down moves from the
# search into the grid, and F stores the selected wallpaper as a favourite. Every step waits on state with a timeout.
# Shots go to $OUT (default ./artifacts/wallpaper-panel-v2).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/wallpaper-panel-v2}
source "$(dirname "$0")/lib.sh"
mkdir -p "$OUT" "$RUNTIME/walls"
export OUT POINTER=$ROOT/compositor/build-debug/tests/pointer-client
python3 -I - "$RUNTIME/walls" <<'PY'
import sys
from PIL import Image
for i, (a, b) in enumerate([((20, 40, 90), (200, 120, 60)), ((10, 90, 80), (230, 220, 180)), ((90, 20, 60), (250, 170, 90)),
                            ((30, 30, 30), (120, 140, 200)), ((200, 210, 230), (60, 80, 140)), ((240, 200, 160), (90, 50, 40)),
                            ((60, 120, 60), (200, 230, 120)), ((15, 15, 40), (90, 60, 160))], 1):
    img = Image.new("RGB", (640, 400))
    img.putdata([tuple(int(a[c] + (b[c] - a[c]) * (x + y) / 1040) for c in range(3)) for y in range(400) for x in range(640)])
    img.save(f"{sys.argv[1]}/wall-{i}.png")
PY
WALLPAPER=${WALLPAPER:-$ROOT/apps/wallpaper/build/andromeda-wallpaper}
[[ -x $WALLPAPER ]] || { echo "build the Wallpaper app first: just build wallpaper" >&2; exit 1; }
boot_headless 1
printf '\n[wallpaper]\ndirectory = "%s"\n' "$RUNTIME/walls" >> "$RUNTIME/home/.config/andromeda/shell/config.toml"
# The shell starts the app its desktop entry names: this build's.
mkdir -p "$RUNTIME/home/.local/share/applications"
sed "s|^Exec=.*|Exec=$WALLPAPER|" "$ROOT/apps/wallpaper/data/dev.andromeda.Wallpaper.desktop" \
  > "$RUNTIME/home/.local/share/applications/dev.andromeda.Wallpaper.desktop"

with_noctalia '
  fail() { echo "FAIL: $*" >&2; exit 1; }
  theme_is() { [[ $("$NOCTALIA" msg theme-mode-get 2> /dev/null) == *"$1"* ]]; }
  settle() { stable_grim "$OUT/now.png"; }
  changed_from() { grim "$OUT/now.png"; ! cmp -s "$1" "$OUT/now.png"; }
  key() { local a=() k; for k in "$@"; do a+=(tap "$k"); done; "$POINTER" 1280 720 "${a[@]}" > /dev/null; }

  "$NOCTALIA" msg theme-mode-set light > /dev/null
  poll_for 5 theme_is light || fail "theme did not become light"
  grim "$OUT/before.png"
  "$NOCTALIA" msg panel-open wallpaper > /dev/null
  poll_for 10 changed_from "$OUT/before.png" || fail "the Wallpaper window did not open"
  settle
  cp "$OUT/now.png" "$OUT/1-light.png"

  "$NOCTALIA" msg theme-mode-set dark > /dev/null
  poll_for 5 theme_is dark || fail "theme did not become dark"
  settle
  cp "$OUT/now.png" "$OUT/2-dark.png"

  # z z z: no file name matches, the state view replaces the grid.
  for try in 1 2 3; do key 44 44 44; poll_for 3 changed_from "$OUT/2-dark.png" && break; done
  settle
  cp "$OUT/now.png" "$OUT/3-no-matches.png"
  cmp -s "$OUT/2-dark.png" "$OUT/3-no-matches.png" && fail "the search did not change the panel"

  # Backspace x3 restores the grid, Down enters it, F stores the first wallpaper as a favourite.
  for try in 1 2 3; do key 14 14 14; poll_for 3 changed_from "$OUT/3-no-matches.png" && break; done
  settle
  # [wallpaper] favorite in overrides.toml lists the stored favourites.
  favourite_saved() {
    local f
    f=$(find "$RUNTIME/home" -name overrides.toml -print -quit)
    [[ -n $f ]] && python3 -I -c "import sys,tomllib; d=tomllib.load(open(sys.argv[1],\"rb\")); sys.exit(0 if any(\"wall-\" in str(x) for x in d.get(\"wallpaper\",{}).get(\"favorite\",[])) else 1)" "$f"
  }
  favourite_saved && fail "a favourite existed before F"
  for try in 1 2 3; do key 108 33; poll_for 3 favourite_saved && break; done
  favourite_saved || fail "F did not store a favourite"
  settle
  cp "$OUT/now.png" "$OUT/4-favourite.png"
  echo PASS
'
