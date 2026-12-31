#!/usr/bin/env bash
# Glass soak in a real running session (the test laptop): moving content under every glass surface, with per-scenario
# GPU frame time, per-output build gaps, compositor and shell CPU, RSS and package power. Runs inside the user's session.
# Needs: the compositor started with ANDROMEDA_FRAME_LOG=$OUT/frames.log, and foot, mpv, ffmpeg, ydotool, notify-send.
# Usage: OUT=/tmp/glass-live SECONDS_PER=12 RECORD=0 tests/glass-live.sh
#   SCENARIOS="cc_over_video worst" runs only those scenarios.
# mpv reads /etc/mpv/mpv.conf (the shipped default, session/mpv/mpv.conf); final numbers need it installed. MPV_ARGS adds options.
#   RECORD=1 also records the screen to $OUT/run.mp4 (wf-recorder costs GPU time: use it on a second pass, not for numbers).
set -uo pipefail
OUT=${OUT:-/tmp/glass-live}
SECONDS_PER=${SECONDS_PER:-12}
RECORD=${RECORD:-0}
GLASS=${GLASS:-}
# REDUCE=1 runs with glass off (Reduce Transparency): the baseline to subtract from a glass run.
REDUCE=${REDUCE:-0}
SHELL_CONF=$HOME/.config/andromeda/shell/config.toml
SETTINGS=${SETTINGS:-$HOME/.config/andromeda/settings.toml}
FRAMES=${FRAMES:-$OUT/frames.log}
RAPL=/sys/class/powercap/intel-rapl:0/energy_uj
export XDG_RUNTIME_DIR=${XDG_RUNTIME_DIR:-/run/user/$(id -u)} WAYLAND_DISPLAY=${WAYLAND_DISPLAY:-wayland-0}
mkdir -p "$OUT"
[[ -s $FRAMES ]] || { echo "no frame log at $FRAMES: start the compositor with ANDROMEDA_FRAME_LOG=$FRAMES" >&2; exit 2; }
# Typing goes through ydotool (a kernel input device, like a real keyboard): wtype uploads a new keymap per character,
# and the shell's keymap parse then dominates its CPU profile.
export YDOTOOL_SOCKET=${YDOTOOL_SOCKET:-$XDG_RUNTIME_DIR/.ydotool_socket}
type_text() { ydotool type --key-delay "$1" "$2" > /dev/null 2>&1; }
backspaces() { for _ in $(seq "$1"); do ydotool key 14:1 14:0 > /dev/null 2>&1; done; }
for t in foot mpv ffmpeg ydotool notify-send busctl; do command -v "$t" > /dev/null || { echo "missing $t" >&2; exit 2; }; done

comp=$(pgrep -xn -u "$(id -u)" andromeda)
# The lock screen's process has the shell's name too.
shellpid=$(systemctl --user show -p MainPID --value andromeda-shell.service 2> /dev/null)
((${shellpid:-0})) || shellpid=$(pgrep -xo -u "$(id -u)" andromeda-shell)
glass0=$(sed -n 's/^glass *= *//p' "$SETTINGS" | head -1); scheme0=$(sed -n "s/^scheme *= *'\?\([a-z]*\)'\?/\1/p" "$SETTINGS" | head -1)
reduce0=$(sed -n 's/^reduce_transparency *= *\([a-z]*\).*/\1/p' "$SETTINGS" | head -1)
banner=0
close_banner() {
  if ((banner)); then
    busctl --user call org.freedesktop.Notifications /org/freedesktop/Notifications org.freedesktop.Notifications CloseNotification u "$banner"
    banner=0
  fi
}
restore() {
  close_banner
  load_stop
  if [[ -n $reduce0 ]]; then set_reduce "$reduce0"; else sed -i '/^reduce_transparency *=/d' "$SETTINGS"; fi
  [[ -f $SHELL_CONF.glass-live ]] && mv "$SHELL_CONF.glass-live" "$SHELL_CONF"
  [[ -f $SHELL_CONF.glass-live-none ]] && rm -f "$SHELL_CONF" "$SHELL_CONF.glass-live-none"
  set_glass "${glass0:-0.5}"; set_scheme "${scheme0:-light}"
  andromeda-shell msg panel-close > /dev/null 2>&1 || true
  kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null
}
trap restore EXIT
set_glass() { sed -i "s/^glass *=.*/glass = $1/" "$SETTINGS"; }
# A second reduce_transparency key makes the whole settings file fail to parse.
set_reduce() {
  sed -i '/^reduce_transparency = true # glass-live$/d' "$SETTINGS"
  if grep -q '^reduce_transparency *=' "$SETTINGS"; then sed -i "s/^reduce_transparency *=.*/reduce_transparency = $1/" "$SETTINGS"
  else sed -i "/^\[appearance\]/a reduce_transparency = $1" "$SETTINGS"; fi
}
set_scheme() { sed -i "s/^scheme *=.*/scheme = '$1'/" "$SETTINGS"; }
msg() { andromeda-shell msg "$@" > /dev/null 2>&1; }
source "$(dirname "${BASH_SOURCE[0]}")/glass-metrics.sh" || exit 1
ticks() { awk '{print $14 + $15}' "/proc/$1/stat" 2> /dev/null || echo 0; }
rss() { awk '/^VmRSS/ {print int($2 / 1024)}' "/proc/$1/status" 2> /dev/null || echo 0; }
mono_ns() { python3 -c 'import time; print(time.monotonic_ns())'; }

# Moving content: a 1080p colour test pattern with a moving bar, and a terminal that scrolls coloured text non-stop.
[[ -s $OUT/motion.mkv ]] || ffmpeg -loglevel error -f lavfi -i "testsrc2=size=1920x1080:rate=60,format=yuv420p" -t 30 \
  -c:v libx264 -preset ultrafast "$OUT/motion.mkv"
# A tiled window takes only a column: test windows run fullscreen (video cropped to fill) so every sheet, banner and
# the center island sit over moving content. Fullscreen hides the side bar islands and the dock.
edges() { sleep 1.5; }
video() { mpv --really-quiet --loop=inf --no-audio ${MPV_ARGS:-} --fs --panscan=1 --title=glass-video "$OUT/motion.mkv" > /dev/null 2>&1 & echo $!; }
scroller() {
  foot --fullscreen --title=glass-scroll -o colors-dark.background=1e1e2e -o colors-light.background=fdf6e3 sh -c \
    'W=$(printf "The quick brown fox jumps over the lazy dog | %.0s" 1 2 3 4 5 6); i=0; while :; do i=$((i+1)); printf "\033[3%dm%06d %s %s\033[0m\n" $((i%7+1)) $i "$(date +%N)" "$W"; done' \
    > /dev/null 2>&1 & echo $!
}

: > "$OUT/scenarios.txt"
scenario() {
  local name=$1; shift
  # What a scenario needs around it is set up before its clock starts.
  if declare -F "before_$name" > /dev/null; then "before_$name"; fi
  local t0 e0 c0 s0; t0=$(mono_ns); e0=$(glass_energy sudo -n); c0=$(ticks "$comp"); s0=$(ticks "$shellpid")
  "$@"
  local t1 e1 c1 s1; t1=$(mono_ns); e1=$(glass_energy sudo -n); c1=$(ticks "$comp"); s1=$(ticks "$shellpid")
  echo "$name $t0 $t1 $e0 $e1 $c0 $c1 $s0 $s1 $(rss "$comp") $(rss "$shellpid")" >> "$OUT/scenarios.txt"
  if declare -F "after_$name" > /dev/null; then "after_$name"; fi
  grim -s 0.5 "$OUT/$name.png" 2> /dev/null || true
}

# The bar islands and the dock over motion: they stop reserving space, and a maximized video runs under them.
s_bar_dock_over_video() {
  if [[ -f $SHELL_CONF ]]; then cp "$SHELL_CONF" "$SHELL_CONF.glass-live"; else : > "$SHELL_CONF.glass-live-none"; fi
  printf '\n[bar.default]\nreserve_space = false\n\n[dock]\nreserve_space = false\n' >> "$SHELL_CONF"
  sleep 1
  mpv --really-quiet --loop=inf --no-audio ${MPV_ARGS:-} --panscan=1 --title=glass-video "$OUT/motion.mkv" > /dev/null 2>&1 &
  local v=$!; sleep 1.2; andromeda msg window-toggle-maximize-to-edges > /dev/null 2>&1
  sleep "$SECONDS_PER"; kill "$v"
  if [[ -f $SHELL_CONF.glass-live ]]; then mv "$SHELL_CONF.glass-live" "$SHELL_CONF"; else rm -f "$SHELL_CONF" "$SHELL_CONF.glass-live-none"; fi
  sleep 1
}
s_idle() { sleep "$SECONDS_PER"; }
# Fullscreen video must go straight to the screen: a "no" here means some node blocks direct scanout.
s_video_full() {
  local v; v=$(video); edges
  echo "video_full direct_scanout: $(andromeda outputs --json 2> /dev/null | jq -r '.[0].direct_scanout.active // "unknown"')" > "$OUT/scanout.txt"
  sleep "$SECONDS_PER"; kill "$v"
}
s_cc_over_video() {
  local v; v=$(video); edges
  local end=$((SECONDS + SECONDS_PER))
  while ((SECONDS < end)); do msg panel-open control-center; sleep 2; msg panel-close control-center; sleep 0.7; done
  kill "$v"
}
# Real use: typing over a still desktop, and over a playing video.
s_launcher_typing() {
  edges
  msg panel-open launcher; sleep 0.5
  local end=$((SECONDS + SECONDS_PER))
  while ((SECONDS < end)); do type_text 60 "firefox settings terminal"; backspaces 25; done
  msg panel-close launcher
}
s_launcher_typing_over_video() {
  local v; v=$(video); edges
  msg panel-open launcher; sleep 0.5
  local end=$((SECONDS + SECONDS_PER))
  while ((SECONDS < end)); do type_text 60 "firefox settings terminal"; backspaces 25; done
  msg panel-close launcher; kill "$v"
}
# Stress, not budgeted: nobody types while the page behind scrolls; the backdrop changes every frame.
s_launcher_typing_over_scroll() {
  local f; f=$(scroller); edges
  msg panel-open launcher; sleep 0.5
  local end=$((SECONDS + SECONDS_PER))
  while ((SECONDS < end)); do type_text 60 "firefox settings terminal"; backspaces 25; done
  msg panel-close launcher; kill "$f"
}
s_cc() {
  edges
  local end=$((SECONDS + SECONDS_PER))
  while ((SECONDS < end)); do msg panel-open control-center; sleep 2; msg panel-close control-center; sleep 0.7; done
}
s_notifications() {
  edges
  for i in $(seq "$SECONDS_PER"); do notify-send -a glass-live -h "string:x-canonical-private-synchronous:glass$i" "Glass test $i" "Banner over the still wallpaper"; sleep 1; done
}
# Only critical banners appear over fullscreen video. Replace one sticky banner so it cannot queue behind itself.
video_banner() {
  banner=$(notify-send -p -r "$banner" -u critical -a glass-live "$1" "$2") || exit 1
}
s_notifications_over_video() {
  local v; v=$(video); edges
  for i in $(seq "$SECONDS_PER"); do video_banner "Glass test $i" "Banner over moving video"; sleep 1; done
  grim -s 0.5 "$OUT/banner.png"
  close_banner
  kill "$v"
}
s_slider_sweep_over_video() {
  local v; v=$(video); edges; msg panel-open control-center
  local end=$((SECONDS + SECONDS_PER))
  while ((SECONDS < end)); do for g in 0.0 0.25 0.5 0.75 1.0 0.5; do set_glass "$g"; sleep 0.5; done; done
  msg panel-close control-center; kill "$v"
}
s_scheme_flip_over_scroll() {
  local f; f=$(scroller); edges; msg panel-open control-center
  local end=$((SECONDS + SECONDS_PER))
  while ((SECONDS < end)); do set_scheme dark; sleep 1.5; set_scheme light; sleep 1.5; done
  msg panel-close control-center; kill "$f"
}
# The overview over motion: open and close it over a video and a scrolling terminal (two live cards). Not in the
# default list: SCENARIOS=overview_open.
s_overview_open() {
  local v f; v=$(video); f=$(scroller); edges
  local end=$((SECONDS + SECONDS_PER))
  while ((SECONDS < end)); do andromeda msg overview-open > /dev/null; sleep 2; andromeda msg overview-close > /dev/null; sleep 0.7; done
  kill "$v" "$f"
}
# Window open and close animations (transient effects) over a video. Not in the default list: SCENARIOS=window_open_close.
s_window_open_close() {
  local v; v=$(video); edges
  local end=$((SECONDS + SECONDS_PER))
  while ((SECONDS < end)); do foot --title=glass-win sh -c 'sleep 1.2' > /dev/null 2>&1; sleep 0.6; done
  kill "$v"
}
s_worst() {
  local v; v=$(video); edges
  msg panel-open launcher
  local end=$((SECONDS + SECONDS_PER))
  while ((SECONDS < end)); do type_text 40 "glass"; backspaces 5
    video_banner "Worst case" "$SECONDS"; done
  close_banner
  msg panel-close launcher; kill "$v"
}

# The control center over a video while the machine is short of everything: LOAD_RAM_MB of memory in all (the rest is
# locked away), and at once an index crawl, previews, a compile on every CPU and an update's work, each in the slice and
# with the weights the real one has. Compare with calm, the same scene without the load. calm.txt and contention.txt: the
# video's lost frames, out-of-memory kills, and whether the compositor and the shell are still the same processes.
# Needs g++, magick, zstd, sudo -n. SCENARIOS="calm contention".
LOAD_RAM_MB=${LOAD_RAM_MB:-4096}
LOAD_DIR=/var/tmp/agent/glass-load
load_stop() {
  [[ -d $LOAD_DIR ]] || return 0
  systemctl --user stop glass-load-index glass-load-previews glass-load-compile 2> /dev/null
  sudo -n systemctl stop glass-load-update glass-load-ram 2> /dev/null
  sudo -n rm -rf "$LOAD_DIR"
}
load_start() {
  local index=${INDEX:-/usr/bin/andromeda-index} away
  for t in "$index" g++ magick zstd; do command -v "$t" > /dev/null || { echo "missing $t" >&2; exit 2; }; done
  mkdir -p "$LOAD_DIR"/{index,previews}
  printf '#include <%s>\n' regex ranges format map functional filesystem > "$LOAD_DIR/unit.cpp"
  echo 'int main() { return std::regex_match("a", std::regex("a+")) ? (int)std::format("{}", 1).size() : 0; }' >> "$LOAD_DIR/unit.cpp"
  magick -size 6000x4000 plasma: "$LOAD_DIR/photo.jpg"
  away=$(($(awk '/^MemTotal/ {print int($2 / 1024)}' /proc/meminfo) - LOAD_RAM_MB))
  if ((away > 0)); then
    sudo -n systemd-run -q --unit=glass-load-ram -p LimitMEMLOCK=infinity -p OOMScoreAdjust=-1000 python3 -I -c "
import ctypes, mmap, signal
held = mmap.mmap(-1, $away << 20)
if ctypes.CDLL(None, use_errno=True).mlock(ctypes.byref(ctypes.c_char.from_buffer(held)), ctypes.c_size_t($away << 20)):
    raise SystemExit('mlock: errno %d' % ctypes.get_errno())
print('locked', flush=True)
signal.pause()"
    for _ in $(seq 100); do [[ $(awk '/^Mlocked/ {print int($2 / 1024)}' /proc/meminfo) -ge $away ]] && break; sleep 0.1; done
    [[ $(awk '/^Mlocked/ {print int($2 / 1024)}' /proc/meminfo) -ge $away ]] || { echo "the memory was not locked away" >&2; exit 1; }
  fi
  systemd-run --user -q --unit=glass-load-index --slice=background.slice -p Nice=10 -p IOSchedulingClass=idle \
    -E XDG_DATA_HOME="$LOAD_DIR/index" -E XDG_CACHE_HOME="$LOAD_DIR/index" -E XDG_STATE_HOME="$LOAD_DIR/index" \
    bash -c "while :; do rm -rf '$LOAD_DIR'/index/*; '$index' crawl /usr; done"
  systemd-run --user -q --unit=glass-load-previews --slice=background.slice -p Nice=10 \
    bash -c "while :; do magick '$LOAD_DIR/photo.jpg' -thumbnail 512x512 '$LOAD_DIR/previews/p.png'; done"
  systemd-run --user -q --unit=glass-load-compile --slice=app.slice \
    bash -c "yes '$LOAD_DIR/unit.cpp' | xargs -P $(nproc) -n 1 g++ -std=c++23 -O2 -c -o /dev/null"
  sudo -n systemd-run -q --unit=glass-load-update -p CPUWeight=30 -p IOWeight=30 \
    bash -c "while :; do tar -C /usr -c include | zstd -T0 -q -f -o '$LOAD_DIR/update.zst'; rm -rf '$LOAD_DIR/update'; mkdir '$LOAD_DIR/update'; tar -C '$LOAD_DIR/update' --zstd -xf '$LOAD_DIR/update.zst'; done"
}
video_drops() {
  python3 -I - "$OUT/mpv.sock" <<'PY'
import json, socket, sys
s = socket.socket(socket.AF_UNIX); s.settimeout(5); s.connect(sys.argv[1]); f = s.makefile("rw")
def get(name):
    f.write(json.dumps({"command": ["get_property", name], "request_id": 1}) + "\n"); f.flush()
    for line in f:
        reply = json.loads(line)
        if reply.get("request_id") == 1:
            return reply.get("data") or 0
print(get("frame-drop-count"), get("decoder-frame-drop-count"), get("vo-delayed-frame-count"))
PY
}
# The control center over a video whose lost frames are counted, into $1.txt.
counted_video() {
  local v end drops0 drops1
  oom0=$(awk '/^oom_kill / {print $2}' /proc/vmstat)
  v=$(MPV_ARGS="${MPV_ARGS:-} --input-ipc-server=$OUT/mpv.sock" video); edges; sleep 2
  drops0=$(video_drops)
  end=$((SECONDS + SECONDS_PER))
  while ((SECONDS < end)); do msg panel-open control-center; sleep 2; msg panel-close control-center; sleep 0.7; done
  drops1=$(video_drops)
  {
    echo "$1: video frames lost by output, decoder, late: $drops0 -> $drops1"
    echo "$1: out-of-memory kills: $(($(awk '/^oom_kill / {print $2}' /proc/vmstat) - oom0))"
    echo "$1: same compositor: $([[ -d /proc/$comp ]] && echo yes || echo no), same shell: $([[ -d /proc/$shellpid ]] && echo yes || echo no)"
  } > "$OUT/$1.txt"
  kill "$v"
}
s_calm() { counted_video calm; }
before_contention() { load_start; }
s_contention() {
  counted_video contention
  local unit
  {
    awk '/^(MemAvailable|SwapFree|Mlocked)/' /proc/meminfo
    for unit in index previews compile; do echo "$unit: $(systemctl --user is-active glass-load-$unit)"; done
    for unit in update ram; do echo "$unit: $(systemctl is-active glass-load-$unit)"; done
  } >> "$OUT/contention.txt"
}
after_contention() { load_stop; }

# The Deck over ten desktops, the video on desktop 3 and a terminal on every desktop; the row starts on desktop 8, out
# of the video's band. Not in the default list: SCENARIOS="deck_idle deck_glide deck_drag deck_open_close"; the config
# needs [overview] style = "deck" and ten workspaces. DECK_DRAG_FROM and DECK_DRAG_TO are screen points on the centre
# card's window and on its right neighbour.
DECK_DRAG_FROM=${DECK_DRAG_FROM:-"960 547"}
DECK_DRAG_TO=${DECK_DRAG_TO:-"1575 547"}
# ydotool's absolute move is a reset to the corner, then a jump that libinput's pointer acceleration doubles.
wm() { andromeda msg "$@" > /dev/null 2>&1; }
pointer_to() { ydotool mousemove --absolute -x "$(($1 / 2))" -y "$(($2 / 2))" > /dev/null 2>&1; }
deck_setup() {
  local n
  for n in $(seq 10); do
    wm workspace-switch:"$n"; sleep 0.4
    foot --title="glass-deck-$n" sh -c 'sleep 7200' > /dev/null 2>&1 &
    sleep 1
  done
  wm workspace-switch:3; sleep 0.5; video > /dev/null; sleep 2
  wm workspace-switch:8; sleep 1
}
deck_glide_to() {
  local steps=$1 key=$2 i
  for i in $(seq "$steps"); do ydotool key "$key:1" "$key:0" > /dev/null 2>&1; sleep 0.45; done
}
s_deck_idle() {
  wm overview-open; sleep "$SECONDS_PER"; wm overview-close
}
s_deck_glide() {
  wm overview-open; sleep 1.5
  local end=$((SECONDS + SECONDS_PER))
  while ((SECONDS < end)); do deck_glide_to 9 106; deck_glide_to 9 105; done
  wm overview-close
}
s_deck_drag() {
  wm overview-open; sleep 1.5
  local end=$((SECONDS + SECONDS_PER)) from to
  while ((SECONDS < end)); do
    for dir in forward back; do
      if [[ $dir == forward ]]; then from=$DECK_DRAG_FROM; to=$DECK_DRAG_TO; else from=$DECK_DRAG_TO; to=$DECK_DRAG_FROM; fi
      # shellcheck disable=SC2086
      set -- $from; pointer_to "$1" "$2"; sleep 0.3
      ydotool click 0x40 > /dev/null 2>&1; sleep 0.2
      local fx=$1 fy=$2 step
      # shellcheck disable=SC2086
      set -- $to
      for step in 1 2 3 4 5 6 7 8 9 10; do
        pointer_to "$((fx + ($1 - fx) * step / 10))" "$((fy + ($2 - fy) * step / 10))"; sleep 0.05
      done
      sleep 0.4; ydotool click 0x80 > /dev/null 2>&1; sleep 1.2
    done
  done
  wm overview-close
}
s_deck_open_close() {
  local end=$((SECONDS + SECONDS_PER))
  while ((SECONDS < end)); do wm overview-open; sleep 1.5; wm overview-close; sleep 0.7; done
}

[[ -n $GLASS ]] && { set_glass "$GLASS"; sleep 1; }
set_reduce "$([[ $REDUCE == 1 ]] && echo true || echo false)"; sleep 1
[[ ${SCENARIOS:-} == *deck_* && ${DECK_SETUP:-1} == 1 ]] && deck_setup
rec=
if [[ $RECORD == 1 ]]; then wf-recorder -f "$OUT/run.mp4" > "$OUT/wf-recorder.log" 2>&1 & rec=$!; sleep 1; fi
for s in ${SCENARIOS:-idle bar_dock_over_video video_full cc cc_over_video launcher_typing launcher_typing_over_video \
  notifications notifications_over_video slider_sweep_over_video scheme_flip_over_scroll launcher_typing_over_scroll worst}; do
  scenario "$s" "s_$s"
  sleep 1
done
[[ -n $rec ]] && { kill -INT "$rec"; wait "$rec" 2> /dev/null; }

# Report. frames.log: start_ns output cpu_ns gpu_ns ...; cols 14/15 = solid-fill boxes / px.
# Frame stats count only the steady part of each scenario: the first SETTLE_S (app start, maximize, first decode) and
# the last TAIL_S (kill, close) are left out. setupGaps includes pairs crossing either boundary.
settle_ns=$(awk -v s="${SETTLE_S:-3.5}" 'BEGIN {printf "%d", s * 1e9}')
tail_ns=$(awk -v s="${TAIL_S:-1.2}" 'BEGIN {printf "%d", s * 1e9}')
printf '%-30s %6s %7s %7s %7s %9s %6s %7s %6s %6s %6s %7s %6s %7s %5s %7s %7s %7s %7s %9s %6s %6s %6s %7s\n' scenario frames p50ms p99ms maxms buildGaps watts comp% shell% compMB shellMB blurKpx lens bdKpx fp16 rec50 rec99 exec50 exec99 setupGaps subN recN execN bakes/f | tee "$OUT/report.txt"
hz=$(getconf CLK_TCK)
while read -r name t0 t1 e0 e1 c0 c1 s0 s1 crss srss; do
  a=$t0; b=$t1
  ((t1 - t0 > settle_ns + tail_ns + 2000000000)) && { a=$((t0 + settle_ns)); b=$((t1 - tail_ns)); }
  read -r gaps setup_gaps < <(glass_build_gaps "$FRAMES" "$t0" "$a" "$b" "$t1") || exit 1
  read -r n p50 p99 mx rec50 rec99 exec50 exec99 _ _ sub_n rec_n exec_n < <(
    glass_frames "$FRAMES" "$a" "$b") || exit 1
  # Effect work per frame (frame log columns 5-11, compositors with fx_frame_stats): mean blur area, lens copies,
  # backdrop rebuild area and FP16 passes.
  read -r bkpx lensn bdkpx fp16 < <(awk -v from="$a" -v to="$b" '$1 >= from && $1 < to && NF >= 11 {n++; b += $6; l += $7; d += $10; f += $11}
    END {if (n == 0) print "- - - -"; else printf "%.0f %.2f %.0f %.2f\n", b / n / 1000, l / n, d / n / 1000, f / n}' "$FRAMES")
  # Frame log column 24: card bakes in the frame, as a mean per frame.
  bakes=$(awk -v from="$a" -v to="$b" '$1 >= from && $1 < to && NF >= 24 {n++; s += $24} END {if (n == 0) print "-"; else printf "%.2f", s / n}' "$FRAMES")

  secs=$(awk -v a="$t0" -v b="$t1" 'BEGIN {print (b - a) / 1e9}')
  watts=$(glass_watts "$e0" "$e1" "$t0" "$t1")
  cpu() { awk -v a="$1" -v b="$2" -v s="$secs" -v hz="$hz" 'BEGIN {printf "%.1f", (b - a) / hz / s * 100}'; }
  printf '%-30s %6d %7s %7s %7s %9s %6s %7s %6s %6s %6s %7s %6s %7s %5s %7s %7s %7s %7s %9s %6s %6s %6s %7s\n' "$name" "$n" "$p50" "$p99" "$mx" "$gaps" "$watts" \
    "$(cpu "$c0" "$c1")" "$(cpu "$s0" "$s1")" "$crss" "$srss" "$bkpx" "$lensn" "$bdkpx" "$fp16" "$rec50" "$rec99" "$exec50" "$exec99" "$setup_gaps" \
    "$sub_n" "$rec_n" "$exec_n" "$bakes" | tee -a "$OUT/report.txt"
done < "$OUT/scenarios.txt"
cat "$OUT/scanout.txt" 2> /dev/null | tee -a "$OUT/report.txt"
cat "$OUT/calm.txt" "$OUT/contention.txt" 2> /dev/null | tee -a "$OUT/report.txt"
echo "buildGaps / setupGaps: intervals >25 ms between logged builds on the same output (steady / other), summed across outputs. Not missed presentations; idle and VRR can cause gaps. n/a = no comparable pair." | tee -a "$OUT/report.txt"
echo "budget: exec99 (own GPU) <= 4.17 ms (25 % of a 60 Hz frame); buildGaps 0 in animated scenarios; p99 adds the submit hand-off and queueing" | tee -a "$OUT/report.txt"
echo "stress rows, reported but not budgeted: launcher_typing_over_scroll, worst" | tee -a "$OUT/report.txt"
