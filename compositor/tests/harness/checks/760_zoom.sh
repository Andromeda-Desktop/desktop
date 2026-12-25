#!/usr/bin/env bash
# The screen magnifier: three zoom-in steps show the part of the output the zoom query reports, scaled up to fill it,
# so the magnified frame matches the unmagnified one cropped to that view and enlarged, and differs from the whole
# output; zoom-reset brings the plain frame back. A mirror of the output reads what the screen shows, and a screenshot
# of the output itself stays unmagnified. A red window with a blue subsurface over a green backdrop gives the frames
# detail to compare.
# harness: outputs=2
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly CLIENT="${ANDROMEDA_SUBSURFACE_CLIENT:-./build-debug/tests/subsurface-client}"
readonly CLIENT_LOG="$ANDROMEDA_RUNTIME_DIR/zoom-client.log"
readonly PLAIN="$ANDROMEDA_RUNTIME_DIR/zoom-plain.png"
readonly ZOOMED="$ANDROMEDA_RUNTIME_DIR/zoom-zoomed.png"
readonly EXPECTED="$ANDROMEDA_RUNTIME_DIR/zoom-expected.png"
readonly RESET="$ANDROMEDA_RUNTIME_DIR/zoom-reset.png"
readonly CAPTURED="$ANDROMEDA_RUNTIME_DIR/zoom-captured.png"

cat >> "$ANDROMEDA_CONFIG" <<CONF

[animation]
duration_ms = 1
curve = "linear"

[colors]
backdrop = "#00FF00FF"
CONF
mirror_open HEADLESS-2 HEADLESS-1

"$CLIENT" "zoom-target" > "$CLIENT_LOG" 2>&1 &
for _ in $(seq 60); do
  grep -q '^mapped$' "$CLIENT_LOG" && break
  sleep 0.05
done
grep -q '^mapped$' "$CLIENT_LOG" || { echo "client never mapped: $(cat "$CLIENT_LOG")"; exit 1; }
mirror_shot "$PLAIN"

zoom_field() { "$ANDROMEDA" zoom --json | jq -r ".[] | select(.name == \"HEADLESS-1\") | .$1"; }
for _ in 1 2 3; do "$ANDROMEDA" msg zoom-in > /dev/null; done
"$ANDROMEDA" settle
factor=$(zoom_field factor)
awk -v f="$factor" 'BEGIN {exit !(f > 1.95 && f < 1.96)}' || { echo "three zoom-in steps gave factor $factor"; exit 1; }
mirror_shot "$ZOOMED"
grim -o HEADLESS-1 "$CAPTURED"

read -r x y w h <<< "$(zoom_field 'view | "\(.x) \(.y) \(.width) \(.height)"')"
read -r out_w out_h <<< "$(magick identify -format '%w %h' "$PLAIN")"
magick "$PLAIN" -crop "$(printf '%.0fx%.0f+%.0f+%.0f' "$w" "$h" "$x" "$y")" +repage -resize "${out_w}x${out_h}!" "$EXPECTED"
rmse() { { magick compare -metric RMSE "$1" "$2" null: 2>&1 || true; } | sed -n 's/.*(\(.*\))/\1/p'; }
magnified=$(rmse "$ZOOMED" "$EXPECTED")
unchanged=$(rmse "$ZOOMED" "$PLAIN")
awk -v m="$magnified" -v u="$unchanged" 'BEGIN {exit !(m < 0.05 && u > 3 * m)}' \
  || { echo "the magnified frame is not the view enlarged: vs expected $magnified, vs plain $unchanged"; exit 1; }
captured=$(rmse "$CAPTURED" "$PLAIN")
awk -v c="$captured" 'BEGIN {exit !(c < 0.01)}' || { echo "a screenshot of the zoomed output is magnified ($captured)"; exit 1; }

"$ANDROMEDA" msg zoom-reset > /dev/null
"$ANDROMEDA" settle
awk -v f="$(zoom_field factor)" 'BEGIN {exit !(f == 1)}' || { echo "zoom-reset left factor $(zoom_field factor)"; exit 1; }
mirror_shot "$RESET"
restored=$(rmse "$RESET" "$PLAIN")
awk -v r="$restored" 'BEGIN {exit !(r < 0.01)}' || { echo "zoom-reset did not bring the plain frame back ($restored)"; exit 1; }

# Each step moves there: a second step and a reset in the middle go on from the factor on screen.
"$ANDROMEDA" clock-freeze > /dev/null
"$ANDROMEDA" msg zoom-in > /dev/null
awk -v f="$(zoom_field factor)" 'BEGIN {exit !(f < 1.01)}' || { echo "a zoom step jumped to $(zoom_field factor)"; exit 1; }
"$ANDROMEDA" clock-advance 50 > /dev/null
middle=$(zoom_field factor)
awk -v f="$middle" 'BEGIN {exit !(f > 1.01 && f < 1.24)}' || { echo "50 ms into a zoom step the factor is $middle"; exit 1; }
for step in zoom-in zoom-reset; do
  middle=$(zoom_field factor)
  "$ANDROMEDA" msg "$step" > /dev/null
  now=$(zoom_field factor)
  awk -v a="$middle" -v b="$now" 'BEGIN {exit !(b - a < 0.01 && a - b < 0.01)}' \
    || { echo "$step in the middle of a step jumped from $middle to $now"; exit 1; }
  "$ANDROMEDA" clock-advance 50 > /dev/null
done
"$ANDROMEDA" clock-resume > /dev/null
"$ANDROMEDA" settle
awk -v f="$(zoom_field factor)" 'BEGIN {exit !(f == 1)}' || { echo "the interrupted zoom rests at $(zoom_field factor)"; exit 1; }

echo "magnified view matched the enlarged crop ($magnified vs $unchanged unzoomed), and zoom-reset restored the frame"
