#!/usr/bin/env bash
# A window under an opaque fullscreen window is occluded: its dsk_surface_v1.presence goes shown (0) -> occluded (1)
# -> shown, it is suspended while covered and resumes when the fullscreen window leaves fullscreen. The wallpaper and a
# widget under the windows follow it; an overlay surface above them stays shown. With the default animations: the
# fullscreen window itself stays shown while it grows and shrinks, its buffer centred in the box it has so far.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly CLIENT="${ANDROMEDA_BACKGROUND_CLIENT:-./build-debug/tests/background-client}"
readonly UNDER_LOG="$ANDROMEDA_RUNTIME_DIR/occluded-under.log"
readonly OVER_LOG="$ANDROMEDA_RUNTIME_DIR/occluded-over.log"
readonly LAYER_CLIENT="${ANDROMEDA_LAYER_CLIENT:-./build-debug/tests/layer-client}"
readonly LAYERS=(wallpaper widget overlay)

declare -A OPTIONS=([wallpaper]="" [widget]=bottom-layer [overlay]=overlay-layer)
declare -A LAYER_FD=()
for name in "${LAYERS[@]}"; do
  mkfifo "$ANDROMEDA_RUNTIME_DIR/$name-control"
  exec {fd}<> "$ANDROMEDA_RUNTIME_DIR/$name-control"
  LAYER_FD[$name]=$fd
  # shellcheck disable=SC2086 # the wallpaper has no option
  LAYER_DSK_VERSION=20 LAYER_CONTROL=1 "$LAYER_CLIENT" HEADLESS-1 0 ${OPTIONS[$name]} <&"$fd" \
    > "$ANDROMEDA_RUNTIME_DIR/$name.log" 2>&1 &
  await_lines "$ANDROMEDA_RUNTIME_DIR/$name.log" ready 1
  printf '%s\n' "dsk-secure $name 0" >&"$fd"
  await_lines "$ANDROMEDA_RUNTIME_DIR/$name.log" "dsk-presence 0" 1
done

"$CLIENT" occluded-under > "$UNDER_LOG" 2>&1 &
await_lines "$UNDER_LOG" "presence 0" 1
"$CLIENT" occluded-over > "$OVER_LOG" 2>&1 &
await_events "$OVER_LOG" mapped 1
"$ANDROMEDA" settle

"$ANDROMEDA" msg window-toggle-fullscreen > /dev/null
await_lines "$UNDER_LOG" "presence 1" 1
await_events "$UNDER_LOG" suspended 1 "the covered window"
# The layers under the windows stay shown until the fullscreen window has grown over them.
await_lines "$ANDROMEDA_RUNTIME_DIR/wallpaper.log" "dsk-presence 1" 1
await_lines "$ANDROMEDA_RUNTIME_DIR/widget.log" "dsk-presence 1" 1

"$ANDROMEDA" msg window-toggle-fullscreen > /dev/null
await_lines "$UNDER_LOG" "presence 0" 2
await_events "$UNDER_LOG" resumed 1 "the uncovered window"
await_lines "$ANDROMEDA_RUNTIME_DIR/wallpaper.log" "dsk-presence 0" 2
await_lines "$ANDROMEDA_RUNTIME_DIR/widget.log" "dsk-presence 0" 2
"$ANDROMEDA" settle

presence=$(grep '^presence ' "$UNDER_LOG" | cut -d' ' -f2 | tr '\n' ' ')
if [[ $presence != "0 1 0 " ]]; then
  echo "presence went '$presence', not '0 1 0 ' (shown, occluded under fullscreen, shown)"
  exit 1
fi
over=$(grep '^presence ' "$OVER_LOG" | cut -d' ' -f2 | sort -u | tr '\n' ' ')
if [[ $over != "0 " ]]; then
  echo "the fullscreen window's presence went '$over', not only shown"
  exit 1
fi
declare -A EXPECTED=([wallpaper]="0 1 0 " [widget]="0 1 0 " [overlay]="0 ")
for name in "${LAYERS[@]}"; do
  layer=$(grep '^dsk-presence ' "$ANDROMEDA_RUNTIME_DIR/$name.log" | cut -d' ' -f2 | tr '\n' ' ')
  if [[ $layer != "${EXPECTED[$name]}" ]]; then
    echo "the $name's presence went '$layer', not '${EXPECTED[$name]}'"
    exit 1
  fi
done
echo "presence $presence; suspended while covered, resumed after; the wallpaper and the widget too"
