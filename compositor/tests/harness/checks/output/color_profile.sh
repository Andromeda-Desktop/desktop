#!/usr/bin/env bash
# color_profile corrects what a display gets and nothing else: a red backdrop reaches a display with a wide P3 profile
# as the P3 mix for that red, with the profile's calibration, while screenshots stay red. Zooming keeps the correction.
# The choice is saved in displays.toml, a file that is no profile is refused with the reason, and removing the profile
# brings the plain color back.
set -euo pipefail

readonly DESKTOP=${ANDROMEDA_DESKTOP_CLIENT:-./build-debug/tests/desktop-client}
readonly DISPLAYS=$(dirname "$ANDROMEDA_CONFIG")/displays.toml
readonly PROFILE="$ANDROMEDA_RUNTIME_DIR/p3 panel.icc"
trap 'rm -f "$DISPLAYS"; "$ANDROMEDA" msg config-reload > /dev/null' EXIT

cat >> "$ANDROMEDA_CONFIG" <<CONF

[include.optional]
files = ["displays.toml"]

[colors]
backdrop = "#FF0000FF"
CONF
"$ANDROMEDA" msg config-reload > /dev/null
python3 "$ANDROMEDA_REPO/tests/harness/icc_profile.py" "$PROFILE" "Test P3" --blue-max 0.8

output=$("$ANDROMEDA" outputs --json | jq -r '.[0].name')
prop_of() { "$DESKTOP" properties-state | grep "^$output $1=" | cut -d= -f2- || true; }
shown() { "$ANDROMEDA" display-pixel "$output 40 300" --json | jq -r '(.ok // .).rgb | join(" ")'; }
# The pixel the display gets, within 2 of R G B.
expect_shown() {
  local got= i
  local -a now want=("$@")
  for _ in $(seq 40); do
    "$ANDROMEDA" settle
    got=$(shown)
    read -ra now <<< "$got"
    for i in 0 1 2; do
      ((now[i] - want[i] <= 2 && want[i] - now[i] <= 2)) || continue 2
    done
    return 0
  done
  echo "the display gets $got, expected $*"
  exit 1
}
expect_screenshot_red() {
  local got
  grim -g '40,300 1x1' "$ANDROMEDA_RUNTIME_DIR/pixel.png"
  got=$(magick "$ANDROMEDA_RUNTIME_DIR/pixel.png" -depth 8 txt:- | grep -o '#[0-9A-Fa-f]\{6\}' | head -n 1)
  [[ ${got^^} == '#FF0000' ]] || { echo "a screenshot shows $got $1, expected #FF0000"; exit 1; }
}
refused() {
  if "$DESKTOP" property-set "$output" color_profile "$1" > /dev/null 2>&1; then
    echo "color_profile $1 was accepted"
    exit 1
  fi
}

expect_shown 255 0 0
[[ -z $(prop_of color_profile_state) ]] || { echo "a profile is reported before one is set"; exit 1; }

"$DESKTOP" property-set "$output" color_profile "$PROFILE"
# sRGB red on a P3 display is 0.915 0.213 0.157; the calibration takes blue to 0.8 of that.
expect_shown 233 54 32
expect_screenshot_red "with a profile"
[[ $(prop_of color_profile) == "$PROFILE" && $(prop_of color_profile_state) == on \
  && $(prop_of color_profile_name) == "Test P3" ]] \
  || { echo "properties: $("$DESKTOP" properties-state | grep color_profile)"; exit 1; }
grep -qF "$PROFILE" "$DISPLAYS" || { echo "the profile is not saved:"; sed 's/^/  | /' "$DISPLAYS"; exit 1; }
"$ANDROMEDA" color --json | jq -e --arg p "$PROFILE" \
  '.outputs[0] | .color_profile == $p and .color_profile_active and .color_profile_error == ""' > /dev/null \
  || { echo "color: $("$ANDROMEDA" color --json | jq -c '.outputs[0]')"; exit 1; }

"$ANDROMEDA" msg zoom-in > /dev/null
expect_shown 233 54 32
expect_screenshot_red "zoomed with a profile"
"$ANDROMEDA" msg zoom-reset > /dev/null

printf 'not a profile' > "$ANDROMEDA_RUNTIME_DIR/bad.icc"
refused "$ANDROMEDA_RUNTIME_DIR/bad.icc"
refused "$ANDROMEDA_RUNTIME_DIR/missing.icc"
refused "relative.icc"
# A headless output has no EDID to take colors from.
refused display
expect_shown 233 54 32

# Another profile under the same name, as a new measurement leaves it, is read again by itself.
python3 "$ANDROMEDA_REPO/tests/harness/icc_profile.py" "$PROFILE" "New P3" --blue-max 0.4
for _ in $(seq 40); do [[ $(prop_of color_profile_name) == "New P3" ]] && break; sleep 0.1; done
[[ $(prop_of color_profile_name) == "New P3" ]] || { echo "the replaced profile still shows as '$(prop_of color_profile_name)'"; exit 1; }
expect_shown 233 54 16

# An old profile with an accent in its name: the file's name stands in, and every list still answers.
readonly ACCENTED="$ANDROMEDA_RUNTIME_DIR/accented.icc"
python3 "$ANDROMEDA_REPO/tests/harness/icc_profile.py" "$ACCENTED" $'\xc9cran'
"$DESKTOP" property-set "$output" color_profile "$ACCENTED"
[[ $(prop_of color_profile_name) == accented ]] || { echo "the accented profile's name is '$(prop_of color_profile_name)'"; exit 1; }
"$ANDROMEDA" color --json | jq -e '.outputs[0].color_profile_name == "accented"' > /dev/null \
  || { echo "color: $("$ANDROMEDA" color --json | jq -c '.outputs[0]')"; exit 1; }

"$DESKTOP" property-set "$output" color_profile ""
expect_shown 255 0 0
[[ -z $(prop_of color_profile_state) ]] || { echo "the removed profile is still reported"; exit 1; }

echo "the display gets corrected color, captures stay plain, the choice is saved, bad files are refused, and removing" \
  "the profile brings the plain color back"
