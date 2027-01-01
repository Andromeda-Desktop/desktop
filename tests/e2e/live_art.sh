#!/usr/bin/env bash
# The live wallpapers of our own keep to the same rules as an SVG that moves: live_wallpaper.sh runs on each. Then each
# that has a night turns to it with the dark appearance and back, and rests at once when it is replaced by a still
# picture, whose cost is measured beside theirs.
# Writes what live_wallpaper.sh writes for each to $OUT/<name>, a picture of each, by day and by night where it has both,
# and clip.mp4 of them. It is taken at half speed and plays at the real one, as a computer without a graphics card draws
# few frames ($OUT: default ./artifacts/live-art).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/live-art}
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
rm -rf "$OUT"
for still in "$root"/andromeda-ui/assets/live/{sakura/day,galaxy/still}.jpg; do
  name=$(basename "$(dirname "$still")")
  WALL=$still OUT=$OUT/$name bash "$here/live_wallpaper.sh" 2>&1 | sed -E "s/^MEASURED /MEASURED $name /"
done

source "$here/lib.sh"
boot_headless 1
cat >> "$RUNTIME/home/.config/andromeda/shell/config.toml" <<TOML
[theme]
mode = "light"
[wallpaper.default]
path = "$root/andromeda-ui/assets/andromeda-wallpaper.png"
TOML
export root
with_noctalia '
  fail() { echo "FAIL: $*" >&2; exit 1; }
  msg() { "$NOCTALIA" msg "$@"; }
  shell_pid=$(pgrep -P $$ -f "$(basename "$NOCTALIA")" | head -n 1)
  # The processor time of the shell: of the threads that stand in for a graphics card here, and of the rest.
  ticks() { cat "/proc/$shell_pid"/task/*/stat | sed -E "s/^[0-9]+ \((.*)\) /\1\t/; s/ [^\t]*\t/\t/" | awk -F"\t" "{ split(\$2, f, \" \"); t[\$1 ~ /llvmpipe/] += f[12] + f[13] } END { print t[1] + 0, t[0] + 0 }"; }
  memory() { awk "/^(RssAnon|RssShmem)/ { sum += \$2 } END { print int(sum / 1024) }" "/proc/$shell_pid/status"; }
  drawn() { msg debug-owners | awk -F"\t" "\$1 == \"shell/wallpaper\" { own += \$4 } END { print own + 0 }"; }
  cost() {
    local draws draws2 rest rest2 own
    read -r draws rest < <(ticks)
    own=$(drawn)
    sleep 8 # real time: the measurement window
    frames=$(( $(drawn) - own ))
    read -r draws2 rest2 < <(ticks)
    echo "MEASURED cost of $1: $frames frames in 8 s, the shell itself $(( (rest2 - rest) * 10 / 8 )) tenths of a percent of a core, drawing without a graphics card $(( (draws2 - draws) / 8 ))%, $(memory) MB"
  }
  rests() { cost "$1"; ((frames <= 4)); }
  # How bright the middle of the top is, 0 to 100.
  light() { grim -g "300,60 200x60" - | magick - -colorspace Gray -format "%[fx:int(mean*100)]" info:; }
  # clip NAME: twelve seconds of it at its real speed.
  clip() {
    local dir=$OUT/frames until=$((SECONDS + 24))
    mkdir -p "$dir"
    printf "[wallpaper.live]\nmotion = \"calm\"\nsmoothness = \"high\"\n" > "$RUNTIME/home/.config/andromeda/shell/live.toml"
    sleep 1
    while ((SECONDS < until)); do grim -l 1 "$dir/$(date +%s%N).png"; done
    rm "$RUNTIME/home/.config/andromeda/shell/live.toml"
    (cd "$dir" && for shot in *.png; do
      echo "file $dir/$shot"
      next=$(printf "%s\n" *.png | grep -A1 -x "$shot" | tail -n 1)
      printf "duration 0%s\n" "$(bc -l <<< "(${next%.png} - ${shot%.png}) / 2000000000")"
    done) > "$OUT/frames.txt"
    ffmpeg -v error -y -f concat -safe 0 -i "$OUT/frames.txt" -vf fps=30 -c:v libx264 -crf 18 -pix_fmt yuv420p "$OUT/$1.mp4"
    echo "clip $1: $(find "$dir" -name "*.png" | wc -l) pictures"
    rm -r "$dir"
  }
  text_is_light() { (($(grim -g "300,0 680x40" - | magick - -colorspace Gray -threshold 75% -format "%[fx:int(mean*10000)]" info:) > 100)); }
  brighter() { (($(light) > $1)); }
  darker() { (($(light) < $1)); }

  WAIT_S=15 wait_for "the panel prewarm did not finish" grep -q "panel prewarm done" "$OUT/noctalia.log"
  WAIT_S=40 wait_for "a still picture draws" rests "a still picture"
  for still in "$root"/andromeda-ui/assets/live/{sakura/day,galaxy/still}.jpg; do
    name=$(basename "$(dirname "$still")")
    msg wallpaper-set "$still" > /dev/null
    WAIT_S=15 wait_for "$name did not start" grep -q "live-$name.*on the GPU" "$OUT/noctalia.log"
    sleep 1
    if [[ $name == galaxy ]]; then
      cost "$name"
      ((frames > 8)) || fail "$name does not move"
      grim "$OUT/$name.png"
      # Dark with either appearance: the bar has to turn its text light from what the wallpaper shows.
      WAIT_S=10 wait_for "the text of the bar stays dark over $name" text_is_light
      clip "$name"
    else
      cost "$name by day"
      ((frames > 8)) || fail "$name does not move"
      grim "$OUT/$name-day.png"
      clip "$name-1-day"
      day=$(light)
      msg theme-mode-set dark > /dev/null
      WAIT_S=15 wait_for "$name has no night" grep -q "live-$name.*night on the GPU" "$OUT/noctalia.log"
      WAIT_S=10 wait_for "the dark appearance left its day: $day" darker $((day / 2))
      sleep 1
      cost "$name by night"
      grim "$OUT/$name-night.png"
      clip "$name-2-night"
      msg theme-mode-set light > /dev/null
      WAIT_S=10 wait_for "the light appearance left its night" brighter $((day * 3 / 4))
    fi
    msg wallpaper-set "$root/andromeda-ui/assets/andromeda-wallpaper.png" > /dev/null
    WAIT_S=40 wait_for "it goes on after $name" rests "the still picture after $name"
  done
' | tee -a "$OUT/measured.txt"
grep "on the GPU" "$OUT/noctalia.log" | sed -E "s/^.*live-/MEASURED /" | sort -u
for part in "$OUT"/*.mp4; do echo "file $part"; done > "$OUT/clip.txt"
ffmpeg -v error -y -f concat -safe 0 -i "$OUT/clip.txt" -c copy "$OUT/clip.mp4"
echo "PASS; artifacts: $OUT"
