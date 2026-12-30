#!/usr/bin/env bash
# With the shipped animation settings, a new tile slides in edge to edge with the real client tile that makes room for
# it, and fades out where it is when it closes, in master, dwindle and scrolling. Frame by frame on the frozen clock: the
# opener's visible width changes over many frames instead of appearing at once, its edge stays with its neighbour's
# (no overlap, no gap opening between them), and a neighbour whose shared edge travels moves over many frames too. Its client redraws at the new size within a frame or two;
# that buffer must not show at its final width while the tile's box is still moving. A closed tile is never carried
# off at full strength by the neighbour taking its space, which still grows over many frames.
set -euo pipefail

source "$ANDROMEDA_HARNESS_LIB"

readonly IMAGE="$ANDROMEDA_RUNTIME_DIR/tiled-reflow-frames.png"
readonly BAND='0,356 1280x8' # grim geometry: a strip across the middle of the output

cat >> "$ANDROMEDA_CONFIG" <<'EOF'

[colors]
backdrop = "#000000FF"

[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0

[appearance.shadow]
enabled = false
EOF

spawn_foot() {
  local title=$1 color=$2
  foot --title="$title" -o "colors-dark.background=$color" -o colors-dark.alpha=1.0 sh -c 'sleep 120' > /dev/null 2>&1 &
  for _ in $(seq 80); do
    window=$("$ANDROMEDA" windows --json | jq -c --arg title "$title" '.[] | select(.title == $title)')
    [[ -n $window ]] && return 0
    sleep 0.025
  done
  echo "timed out waiting for $title"
  return 1
}

# "red_left red_right blue_left blue_right" along a band across the middle of the output; right edges are exclusive,
# and an absent colour reads as 0 0.
sample() {
  grim -l 0 -g "$BAND" "$IMAGE"
  local rx rw bx bw
  read -r rx _ rw _ < <("$ANDROMEDA_PIXEL_PROBE" "$IMAGE" bbox 'r > 0.8 && g < 0.1 && b < 0.1')
  read -r bx _ bw _ < <("$ANDROMEDA_PIXEL_PROBE" "$IMAGE" bbox 'r < 0.1 && g < 0.1 && b > 0.8')
  echo "$rx $((rx + rw)) $bx $((bx + bw))"
}

# Fails when a series that travels covers most of its travel in one frame, or lands in too few frames.
assert_moves() {
  local what=$1 before=$2 final=$3
  shift 3
  local travel=$((before > final ? before - final : final - before))
  local previous=$before largest=0 moving=0 step value
  for value in "$@"; do
    step=$((value > previous ? value - previous : previous - value))
    ((step > largest)) && largest=$step
    ((step > 2)) && moving=$((moving + 1))
    previous=$value
  done
  if ((largest * 100 > travel * 35 || moving < 6)); then
    echo "$what jumped instead of moving: $before -> $final, largest step $largest, frames moving $moving: $*"
    exit 1
  fi
}

# Steps the frozen clock one 60 Hz frame at a time, giving the clients a moment to answer each configure.
watch() {
  local what=$1 first=$2
  local reds=() blues=() gaps=() rl rr bl br
  read -r rl rr bl br <<< "$first"
  local red_before=$rr blue_before=$((br - bl))
  for _ in $(seq 30); do
    sleep 0.03 # real time: lets the clients answer the frame's configures before the next clock step
    "$ANDROMEDA" clock-advance 16 > /dev/null
    read -r rl rr bl br < <(sample)
    if ((rr > rl && br > bl && rl < bl && rr > bl)); then
      echo "$what: the new tile overlaps its neighbour: red $rl-$rr, blue $bl-$br"
      exit 1
    fi
    ((rr > rl && br > bl)) && gaps+=("$rl-$rr,$bl-$br")
    reds+=("$rr")
    blues+=("$((br - bl))")
  done
  "$ANDROMEDA" clock-advance 2000 > /dev/null
  "$ANDROMEDA" settle > /dev/null
  read -r rl rr bl br < <(sample)
  local red_final=$rr blue_final=$((br - bl))
  # The space right of the neighbour when it is alone; a tile in motion may never leave more than that between them.
  local alone=$((blue_before == 0 ? red_before : red_final))
  local slack=$((1280 - alone > 32 ? 1280 - alone : 32)) pair
  for pair in "${gaps[@]}"; do
    IFS=',-' read -r rl rr bl br <<< "$pair"
    if ((bl - rr > slack)); then
      echo "$what: the new tile's edge left its neighbour's: red $rl-$rr, blue $bl-$br"
      exit 1
    fi
  done
  assert_moves "$what: the new tile" "$blue_before" "$blue_final" "${blues[@]}"
  local red_travel=$((red_before > red_final ? red_before - red_final : red_final - red_before))
  if ((red_travel >= 100)); then
    assert_moves "$what: its neighbour" "$red_before" "$red_final" "${reds[@]}"
  fi
}

watch_close() {
  local what=$1 first=$2
  local reds=() rl rr bl br frame=0 strong=0
  read -r rl rr bl br <<< "$first"
  local red_before=$rr
  for _ in $(seq 30); do
    sleep 0.03 # real time: lets the clients answer the frame's configures before the next clock step
    "$ANDROMEDA" clock-advance 16 > /dev/null
    frame=$((frame + 1))
    read -r rl rr bl br < <(sample)
    ((br > bl)) && strong=$frame
    reds+=("$rr")
  done
  "$ANDROMEDA" clock-advance 2000 > /dev/null
  "$ANDROMEDA" settle > /dev/null
  read -r rl rr bl br < <(sample)
  if ((strong > 3)); then
    echo "$what: the closed tile still showed at full strength $strong frames after the close instead of fading"
    exit 1
  fi
  local red_final=$rr
  local red_travel=$((red_before > red_final ? red_before - red_final : red_final - red_before))
  if ((red_travel >= 100)); then
    assert_moves "$what: its neighbour" "$red_before" "$red_final" "${reds[@]}"
  fi
}

run_layout() {
  local mode=$1
  "$ANDROMEDA" msg "workspace-set-layout:$mode" > /dev/null
  "$ANDROMEDA" clock-freeze > /dev/null
  spawn_foot "$mode-survivor" ff0000
  "$ANDROMEDA" clock-advance 2000 > /dev/null
  "$ANDROMEDA" settle > /dev/null

  local first
  first=$(sample)
  spawn_foot "$mode-opener" 0000ff
  local opener=$window
  watch "$mode open" "$first"

  first=$(sample)
  close_window "$(jq -r .id <<< "$opener")"
  watch_close "$mode close" "$first"

  "$ANDROMEDA" msg "window-close:$(jq -r .id <<< "$("$ANDROMEDA" windows --json | jq -c --arg t "$mode-survivor" '.[] | select(.title == $t)')")" > /dev/null
  "$ANDROMEDA" clock-advance 2000 > /dev/null
  "$ANDROMEDA" clock-resume > /dev/null
  await_count 0
}

run_layout master
run_layout dwindle
run_layout scrolling
echo "new tiles slid in edge to edge with their neighbours and faded out in place in master, dwindle and scrolling"
