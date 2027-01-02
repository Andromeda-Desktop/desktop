#!/usr/bin/env bash
# The desktop and lock screen editor with its worst-case data, 24 overlapping widgets on 1920x1200, against
# tests/editor-limits.tsv (name, limit, why): what a drag, a resize and a slider redraw and lay out per frame, and the
# frames and wake-ups at rest with the editor open and after it. Counts only, so the speed of the machine does not
# matter; times and memory are printed. Fails above a limit and for a count without one.
# PARTS="desktop" or PARTS="lock" runs one half, so that two runs can share the time.
# Pictures, logs and every value go to $OUT (default ./artifacts/editor-limits).
set -euo pipefail
export PARTS=${PARTS:-desktop lock}
OUT=${OUT:-$(pwd)/artifacts/editor-limits}
source "$(dirname "$0")/lib.sh"
source "$ROOT/tests/e2e/measure.sh"
rm -rf "$OUT"
mkdir -p "$OUT"
export POINTER=$ROOT/compositor/build-debug/tests/pointer-client BEFORE_NOCTALIA=start_a11y_bus
export ANDROMEDA_IDLE_PROFILE=1 ANDROMEDA_FRAME_LOG=$OUT/frames.log WINDOW_S=12
boot_headless 1
measured_at_scale_1
printf '\n[output.HEADLESS-1]\nmode = "1920x1200"\nscale = 1\n' >> "$RUNTIME/andromeda.toml"
"$ANDROMEDA" msg config-reload > /dev/null 2>&1 || true

widget() { # ID TYPE X Y WIDTH HEIGHT [SETTING...]
  local section=${SECTION:-desktop_widgets}
  printf '\n[%s.widget.%s]\ntype = "%s"\noutput = "HEADLESS-1"\nx = %s\ny = %s\nwidth = %s\nheight = %s\n' "$section" "${@:1:6}"
  printf '[%s.widget.%s.settings]\n' "$section" "$1"
  printf '%s\n' "${@:7}"
}
{
  # Not system and sysmon: they show live values, which are never at rest.
  cards=(weather media_player calendar todo month nepali_calendar countdown world_clock phone battery focus photo
    quick recent_files notes volume button label weather todo calendar month)
  printf '\n[weather]\nenabled = false\n\n[wallpaper]\nenabled = true\n\n[wallpaper.default]\npath = "%s"\n' \
    "$ROOT/andromeda-ui/assets/andromeda-wallpaper.png"
  printf '\n[desktop_widgets]\nenabled = true\nschema_version = 4\nwidget_order = ["clock", "words"'
  for i in "${!cards[@]}"; do printf ', "card%d"' "$i"; done
  printf ']\n'
  widget clock clock 0.5 0.2 900 300 'size = 200.0' 'material = "glass"' 'behind = true'
  widget words words 0.5 0.42 600 140 'text = "Hello"' 'size = 84.0'
  # Every card lies over the one before it. The last one is on top, where the drag takes it.
  for i in "${!cards[@]}"; do
    widget "card$i" "${cards[i]}" "$(awk -v i="$i" 'BEGIN { print 0.12 + (i % 11) * 0.072 }')" \
      "$(awk -v i="$i" 'BEGIN { print 0.46 + int(i / 11) * 0.14 }')" 320 200
  done
  locks=(month world_clock battery weather countdown nepali_calendar media_player volume label month)
  printf '\n[lockscreen]\nplaced = true\nlayout = "picture"\n\n[lockscreen_widgets]\nenabled = true\nschema_version = 4\nwidget_order = ["lock0"'
  for i in "${!locks[@]}"; do ((i == 0)) || printf ', "lock%d"' "$i"; done
  printf ']\n'
  for i in "${!locks[@]}"; do
    SECTION=lockscreen_widgets widget "lock$i" "${locks[i]}" "$(awk -v i="$i" 'BEGIN { print 0.14 + (i % 5) * 0.18 }')" \
      "$(awk -v i="$i" 'BEGIN { print 0.5 + int(i / 5) * 0.2 }')" 320 190
  done
} >> "$RUNTIME/home/.config/andromeda/shell/config.toml"

body() {
  fail() { echo "FAIL: $*" >&2; exit 1; }
  check_shell
  WAIT_S=15
  cpu_ms() { sed 's/.*) //' "/proc/$shell/stat" | awk -v hz="$(getconf CLK_TCK)" '{ print ($12 + $13) * 1000 / hz }'; }
  drawn() { awk '$16 > 0 { n++ } END { print n + 0 }' "$1"; }
  # scene NAME COMMAND...: kilopixels redrawn per frame that drew (a busy machine adds empty ones), and layouts per frame of the shell's surfaces, while COMMAND runs.
  scene() {
    local name=$1 frame0 log0 cpu0 try=${TRY:-1}
    shift
    settle_shell
    new_profile
    log0=$(lines "$OUT/noctalia.log") frame0=$(lines "$OUT/frames.log") cpu0=$(cpu_ms)
    "$@"
    settle_shell
    sleep 0.3
    echo "${name}_cpu_ms=$(($(cpu_ms) - cpu0))" >> "$OUT/times"
    new_profile
    tail -n +"$((frame0 + 1))" "$OUT/frames.log" > "$OUT/$name.frames"
    tail -n +"$((log0 + 1))" "$OUT/noctalia.log" | grep "idle profile surface " > "$OUT/$name.profile" || true
    # A busy machine takes many steps of a drag in one frame, which then covers more than a frame of a hand does.
    if [[ $1 == drag ]] && (($(drawn "$OUT/$name.frames") < 60)); then
      ((try < 3)) || fail "$name: the machine is too busy, $(drawn "$OUT/$name.frames") frames for 120 steps"
      TRY=$((try + 1)) scene "$name" "$@"
      return
    fi
    echo "${name}_frames=$(lines "$OUT/$name.frames")" >> "$OUT/times"
    awk '$16 > 0 { drew = 1 } END { exit !drew }' "$OUT/$name.frames" || fail "$name drew nothing"
    # The longest mean layout of one surface: the processor's time depends on the machine, so it is only printed.
    awk -v name="$name" 'match($0, /prepare=[0-9]+ [0-9.]+ms/) {
      split(substr($0, RSTART + 8, RLENGTH - 10), n, " "); if (n[1] >= 10 && n[2] / n[1] > most) most = n[2] / n[1] }
      END { printf "%s_layout_ms=%.1f\n", name, most }' "$OUT/$name.profile" >> "$OUT/times"
    result "${name}_kpx" "$(awk '$16 > 0 { px += $16; n++ } END { printf "%d", px / n / 1000 }' "$OUT/$name.frames")"
    result "${name}_layouts" "$(awk '
      match($0, /frame\/render=[0-9]+\/[0-9]+/) { split(substr($0, RSTART + 13, RLENGTH - 13), n, "/"); drawn += n[2] }
      match($0, /prepare=[0-9]+/) { laid += substr($0, RSTART + 8, RLENGTH - 8) }
      END { printf "%d", drawn ? 100 * laid / drawn : 0 }' "$OUT/$name.profile")"
  }
  # drag X Y DX DY: there and back, 60 steps each way, as a hand does.
  drag() {
    local steps=() i k
    for i in {1..120}; do
      k=$((i > 60 ? 120 - i : i))
      steps+=(move $(($1 + $3 * k / 60)) $(($2 + $4 * k / 60)) pause 16)
    done
    "$POINTER" 1920 1200 move "$1" "$2" press 272 "${steps[@]}" release 272 > /dev/null
  }
  click() { "$POINTER" 1920 1200 move "$1" "$2" click 272 > /dev/null; settle_shell; }
  rest() { # NAME
    rest_window :
    result "${1}_rest_frames" "$rest_frames"
    result "${1}_rest_timeouts" "$rest_timers"
  }
  box() { # ID: left, top, right and bottom
    "$ANDROMEDA" layers --json | jq -r --arg id "-$1" \
      '[.[] | select(.mapped and (.namespace | startswith("andromeda-desktop-widget-") and endswith($id)))][0] | "\(.x) \(.y) \(.x + .w) \(.y + .h)"'
  }

  wtype -s 3600000 &
  sleep 3
  grim "$OUT/0-desktop.png"
  msg desktop-widgets-edit > /dev/null
  sleep 3
  grim "$OUT/1-open.png"
  "$ANDROMEDA" layers --json > "$OUT/layers.json"
  if [[ $PARTS == *desktop* ]]; then desktop_part; fi
  if [[ $PARTS == *lock* ]]; then lock_part; fi
  msg desktop-widgets-exit > /dev/null
  sleep 2
  grim "$OUT/8-left.png"
  rest left
  result memory_mib "$(awk '/^(Private_Dirty|SwapPss):/ { kib += $2 } END { printf "%d", kib / 1024 }' "/proc/$shell/smaps_rollup")"
}
desktop_part() {
  rest open
  local left top right bottom x y
  read -r left top right bottom < <(box card21)
  x=$(((left + right) / 2)) y=$(((top + bottom) / 2))
  scene card_drag drag "$x" "$y" -500 -260
  grim "$OUT/2-dragged.png"
  click "$x" "$y"
  read -r left top right bottom < <(box card21)
  scene card_resize drag "$right" "$bottom" 180 90
  read -r left top right bottom < <(box clock)
  x=$(((left + right) / 2)) y=$(((top + bottom) / 2))
  scene clock_drag drag "$x" "$y" 260 120
  click "$x" "$y"
  read -r left top right bottom < <(box clock)
  scene clock_resize drag "$right" "$bottom" 160 60
  # Its card opened with the click.
  sleep 1
  grim "$OUT/3-clock.png"
  # The handle of Size, on both sides.
  scene clock_slider drag 1760 380 90 0
  result clock_slider_blur_kpx "$(awk '$5 > 0 { px += $6; n++ } END { printf "%d", n ? px / n / 1000 : 0 }' "$OUT/clock_slider.frames")"
  grim "$OUT/4-clock-slid.png"
  press "Widgets"
  sleep 1
  scene tidy_up press "Tidy Up"
  grim "$OUT/5-tidy.png"
  local before
  before=$(box card21)
  # By the mouse: the island has a button of the same name.
  scene undo click 796 32
  [[ $(box card21) != "$before" ]] || fail "Undo left the widgets where Tidy Up put them"
}
lock_part() {
  press "Clock"
  press "Lock Screen"
  sleep 3
  grim "$OUT/6-lock.png"
  scene lock_slider drag 1810 318 -50 0
  grim "$OUT/7-lock-slid.png"
  # Last: a picked card closes the clock's tools.
  scene lock_card_drag drag 960 600 -300 -150
  grim "$OUT/7-lock-dragged.png"
  rest lock
  press "Desktop"
  sleep 3
}
export -f body desktop_part lock_part
measure_run body

failed=0
while IFS='=' read -r name value; do
  IFS=$'\t' read -r _ limit why <<< "$(grep -P "^$name\t" "$ROOT/tests/editor-limits.tsv" || true)"
  if [[ -z ${limit:-} ]]; then
    echo "FAIL $name $value: no limit in tests/editor-limits.tsv"
    failed=1
  elif ((value > limit)); then
    echo "FAIL $name $value, limit $limit: $why"
    failed=1
  else
    echo "ok   $name $value (limit $limit)"
  fi
done < "$OUT/result"
sed 's/^/     /' "$OUT/times"
((failed == 0)) && echo "PASS: the editor stays within its limits; artifacts: $OUT"
exit "$failed"
