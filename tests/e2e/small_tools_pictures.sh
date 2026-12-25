#!/usr/bin/env bash
# Throwaway, never for next: the small tools in the running desktop, as pictures in the log.
set -uo pipefail
OUT=${OUT:-$(pwd)/artifacts/small-tools-pictures}
source "$(dirname "$0")/lib.sh"
mkdir -p "$OUT" "$RUNTIME/walls"
python3 -I - "$RUNTIME/walls" <<'PY'
import sys, math, random
from PIL import Image, ImageDraw, ImageFilter
W, H = 2880, 1800
# sky top, sky bottom, sun colour, sun height (share of the picture), four hills from far to near
looks = {
    "1 Morning": ((126, 170, 214), (250, 206, 176), (255, 238, 205), .50, [(170, 160, 190), (128, 136, 164), (84, 104, 128), (46, 66, 84)]),
    "2 Day": ((62, 140, 214), (178, 218, 240), (255, 250, 230), .20, [(140, 180, 200), (96, 152, 150), (62, 122, 98), (34, 86, 62)]),
    "3 Evening": ((70, 56, 118), (246, 140, 92), (255, 196, 120), .56, [(168, 96, 116), (122, 66, 100), (78, 44, 80), (40, 26, 54)]),
    "4 Night": ((8, 14, 36), (34, 50, 92), (226, 232, 244), .22, [(40, 54, 92), (28, 40, 74), (18, 28, 54), (10, 16, 34)]),
    "Lagoon": ((20, 120, 150), (150, 220, 214), (255, 255, 255), .30, [(110, 190, 196), (66, 152, 164), (32, 112, 128), (14, 74, 92)]),
    "Slate": ((70, 76, 88), (170, 176, 186), (240, 240, 240), .34, [(140, 146, 158), (108, 114, 128), (76, 82, 96), (44, 50, 62)]),
}
for name, (top, low, sun, at, hills) in looks.items():
    sky = Image.new("RGB", (1, H)); sky.putdata([tuple(int(top[c] + (low[c] - top[c]) * min(1, y / (H * .62))) for c in range(3)) for y in range(H)])
    im = sky.resize((W, H)); d = ImageDraw.Draw(im)
    if name == "4 Night":
        r = random.Random(4)
        for _ in range(420):
            x, y, s = r.randrange(W), r.randrange(int(H * .6)), r.choice((1, 1, 2, 3)); d.ellipse((x, y, x + s, y + s), fill=(200, 210, 235))
    sx, sy, sr = int(W * .68), int(H * at), 96 if name == "4 Night" else 120
    d.ellipse((sx - sr, sy - sr, sx + sr, sy + sr), fill=sun)
    for i, colour in enumerate(hills):
        base = H * (.60 + .11 * i); a = 150 - 18 * i
        d.polygon([(0, H)] + [(x, base - a * (math.sin(x / (430 - 60 * i) + i * 1.7) * .6 + math.sin(x / (170 + 25 * i) + i) * .28 + .3)) for x in range(0, W + 20, 20)] + [(W, H)], fill=colour)
    im.save(f"{sys.argv[1]}/{name}.jpg", quality=92)
PY
boot() {
  boot_headless 1
}
clock() { date -d "$1 minutes" +%H:%M; }
export OUT POINTER=$ROOT/compositor/build-debug/tests/pointer-client CONFIG=$RUNTIME/home/.config/andromeda/shell/config.toml
printf '\n[output.HEADLESS-1]\nmode = "2880x1800@60"\nscale = 2\n' > "$RUNTIME/extra.toml"
cat "$RUNTIME/extra.toml" > /dev/null; boot
cat "$RUNTIME/extra.toml" >> "$RUNTIME/andromeda.toml"
run "$ANDROMEDA" msg config-reload > /dev/null || true
sleep 1
{
  printf '\n[wallpaper]\ndirectory = "%s"\n\n[wallpaper.automation]\nenabled = true\norder = "time-of-day"\n' "$RUNTIME/walls"
  printf 'morning = "%s"\nday = "%s"\nevening = "%s"\nnight = "%s"\n' "$RUNTIME/walls/1 Morning.jpg" "$RUNTIME/walls/2 Day.jpg" "$RUNTIME/walls/3 Evening.jpg" "$RUNTIME/walls/4 Night.jpg"
  printf '\n[location]\ncustom_schedule = true\nsunrise = "%s"\nsunset = "%s"\n' "$(clock -60)" "$(clock +600)"
} >> "$CONFIG"

# In the clock's order: sunrise an hour ago is morning, four hours ago day; sunset now evening, two hours ago night.
export AT_DAY="$(clock -240) $(clock +420)" AT_EVENING="$(clock -700) $(clock +5)" AT_NIGHT="$(clock -800) $(clock -120)"
with_noctalia '
  pictures=()
  view() { grim "$OUT/$1.png"; magick "$OUT/$1.png" -resize 1700x -quality 84 "$OUT/$1.jpg"; pictures+=("$1"); }
  sun() { sed -i "s/^sunrise = .*/sunrise = \"$1\"/; s/^sunset = .*/sunset = \"$2\"/" "$CONFIG"; }
  told() { grep -a "this part of the day" "$OUT/noctalia.log" | tail -1 | grep -q "$1"; }
  mode() { "$NOCTALIA" msg theme-mode-set "$1" > /dev/null; sleep 1.5; }
  mode light
  poll_for 20 told Morning && echo "MORNING shown at start" || echo "FAIL morning: $(grep -a "part of the day" "$OUT/noctalia.log")"
  "$NOCTALIA" msg settings-open wallpaper > /dev/null; sleep 4
  view "Wallpaper light"
  sun $AT_DAY; poll_for 75 told Day && echo "DAY after a change" || echo "FAIL day"
  sun $AT_EVENING; poll_for 75 told Evening && echo "EVENING after a change" || echo "FAIL evening"
  sun $AT_NIGHT; poll_for 75 told Night && echo "NIGHT after a change" || echo "FAIL night"
  mode dark; sleep 2
  view "Wallpaper dark"
  "$NOCTALIA" msg settings-open mouse > /dev/null; sleep 3
  view "Mouse dark"
  mode light
  view "Mouse light"
  "$ANDROMEDA" msg window-close > /dev/null || true
  sleep 1
  # Snippets
  printf "Lakeside 6\nPokhara 33700, Nepal" | wl-copy > /dev/null 2>&1; sleep 0.5
  open_launcher "/snip office"; sleep 1
  "$POINTER" 1440 900 tap 28 > /dev/null; sleep 1
  mkdir -p "$HOME/.config/andromeda/shell/snippets"
  printf "Hi {clipboard},\n\nThank you for writing. I will come back to you by {date}.\n" > "$HOME/.config/andromeda/shell/snippets/thanks reply.txt"
  ls -l "$HOME/.config/andromeda/shell/snippets"
  open_launcher "/snip"; sleep 1
  view "Snippets light"
  mode dark
  open_launcher "thanks"; sleep 1
  view "Snippets dark"
  "$NOCTALIA" msg panel-close > /dev/null
  for n in "${pictures[@]}"; do echo "PICTURE $n|$(base64 -w0 "$OUT/$n.jpg")"; done
' > /tmp/small.log 2>&1 < /dev/null
tail -n 14 /tmp/small.log
exit 1
