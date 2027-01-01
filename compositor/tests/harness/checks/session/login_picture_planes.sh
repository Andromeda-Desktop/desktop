#!/usr/bin/env bash
# The login screen's last picture can lie on several display planes: a window on a plane of its own leaves the picture
# black where it shows. The session holds all of them as one picture, also halfway through the cross into the desktop.
set -euo pipefail

source "$ANDROMEDA_HARNESS_LIB"
fail() { echo "$1"; exit 1; }

readonly SCREENSHOT="$ANDROMEDA_RUNTIME_DIR/login-picture-planes.png"

cat >> "$ANDROMEDA_CONFIG" <<'CONFIG'

[colors]
backdrop = "#00FF00FF"
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null
"$ANDROMEDA" settle > /dev/null

# Red and green at the strip along the top, then at the part below it.
look() {
  grim -o HEADLESS-1 "$SCREENSHOT"
  magick "$SCREENSHOT" -format \
    "%[fx:int(255*p{40,40}.r)] %[fx:int(255*p{40,40}.g)] %[fx:int(255*p{40,h-40}.r)] %[fx:int(255*p{40,h-40}.g)]\n" info:
}

read -r _ green _ below < <(look)
((green > 240 && below > 240)) || fail "want the green desktop first, got green $green at the top and $below below"

"$ANDROMEDA" login-picture-test hold-planes > /dev/null
"$ANDROMEDA" settle > /dev/null
read -r red green below_red below < <(look)
((red > 240 && green < 15)) || fail "the strip of the held picture: want red, got red $red green $green"
((below > 240 && below_red < 15)) || fail "the held picture is red $below_red green $below where the second plane was"

# Both the held picture and the desktop are green below the strip: so is every step of the cross.
"$ANDROMEDA" clock-freeze > /dev/null
"$ANDROMEDA" login-picture-test show > /dev/null
halfway=0
for _ in $(seq 60); do
  "$ANDROMEDA" clock-advance 16 > /dev/null
  read -r red _ _ below < <(look)
  ((below > 235)) || fail "the cross shows through the second plane: green $below at red $red"
  if ((red < 200 && red > 50)); then halfway=1; fi
  ((red > 15)) || break
done
"$ANDROMEDA" clock-resume > /dev/null
((halfway)) || fail "no frame halfway through the cross was seen, last red $red"
((red <= 15)) || fail "the held picture did not go, last red $red"

echo "a login picture on two planes is held and crossed as one"
