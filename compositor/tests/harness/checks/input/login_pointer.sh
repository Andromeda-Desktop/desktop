#!/usr/bin/env bash
# The pointer starts where the login screen's pointer plane was, on the same output, and moves on from there under the
# login picture. A plane that is no pointer on the screen, or none at all, leaves it where it is.
# harness: outputs=2
set -euo pipefail

source "$ANDROMEDA_HARNESS_LIB"

# A pointer picture is at most this many pixels: its hot spot lies inside.
readonly PICTURE=64

# Covers the desktop, with the plane on output $1 at $2,$3 of size $4x$5, and prints "x y image".
hold() {
  "$ANDROMEDA" login-picture-test "hold $*" --json | jq -r '"\(.x) \(.y) \(.image)"'
}
uncover() {
  "$ANDROMEDA" login-picture-test show > /dev/null
  "$ANDROMEDA" settle
}
# Whether "x y image" in $1 lies at most a hot spot right of and below $2,$3.
near() {
  local x y image
  read -r x y image <<< "$1"
  awk -v x="$x" -v y="$y" -v left="$2" -v top="$3" -v size="$PICTURE" \
    'BEGIN { exit !(x >= left && x < left + size && y >= top && y < top + size) }' && [[ $image == default ]]
}

corner() {
  "$ANDROMEDA" outputs --json | jq -r --arg name "$1" '.[] | select(.name == $name).position | "\(.x) \(.y)"'
}

read -r first_x first_y <<< "$(corner HEADLESS-1)"
read -r second_x second_y <<< "$(corner HEADLESS-2)"
if [[ "$first_x $first_y" == "$second_x $second_y" ]]; then
  echo "both outputs lie at $first_x $first_y"
  exit 1
fi

for output in "HEADLESS-1 $first_x $first_y" "HEADLESS-2 $second_x $second_y"; do
  read -r name left top <<< "$output"
  place=$(hold "$name" 300 200 "$PICTURE" "$PICTURE")
  near "$place" "$((left + 300))" "$((top + 200))" || {
    echo "the pointer is at '$place', not at the login screen's place 300 200 on $output"
    exit 1
  }
done
read -r x y _ <<< "$place"
"$ANDROMEDA_POINTER_CLIENT" 1280 720 relative 40 30
moved=$("$ANDROMEDA" login-picture-test show --json | jq -r '"\(.x) \(.y)"')
if ! awk -v now="$moved" -v x="$x" -v y="$y" 'BEGIN { split(now, n, " "); exit !(n[1] == x + 40 && n[2] == y + 30) }'; then
  echo "under the login picture the pointer went from $x $y to $moved, expected 40 30 further"
  exit 1
fi
"$ANDROMEDA" settle

# The picture's corner lies outside the screen when the pointer is at an edge.
place=$(hold HEADLESS-1 -1 -1 "$PICTURE" "$PICTURE")
near "$place" "$first_x" "$first_y" || {
  echo "a pointer at the top left edge came out at '$place'"
  exit 1
}
uncover

for plane in "" "HEADLESS-9 300 200 64 64" "HEADLESS-1 -2147483648 200 64 64" "HEADLESS-1 5000 200 64 64" \
  "HEADLESS-1 300 200 0 64" "HEADLESS-1 0 0 1280 720"; do
  # shellcheck disable=SC2086
  after=$(hold $plane)
  if [[ $after != "$place" ]]; then
    echo "the plane '$plane' moved the pointer from '$place' to '$after'"
    exit 1
  fi
  uncover
done

echo "the pointer goes on from the login screen's place, and only from a real one"
