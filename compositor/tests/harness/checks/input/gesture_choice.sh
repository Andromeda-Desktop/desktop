#!/usr/bin/env bash
# Touchpad gestures do what [gestures] says: a swipe takes another gesture's use, runs its own actions once or per step,
# or does nothing, a pinch the same, and a use set from a settings app holds until it is cleared.
set -euo pipefail
readonly DESKTOP=${ANDROMEDA_DESKTOP_CLIENT:-./build-debug/tests/desktop-client}
readonly SAVED=$(dirname "$ANDROMEDA_CONFIG")/settings.toml
readonly RUNS="$ANDROMEDA_RUNTIME_DIR/gesture-runs"
trap 'rm -f "$SAVED"' EXIT

clock=1000
swipe() { # <fingers> <dx> <dy> per reading, ten readings
  "$ANDROMEDA" swipe-test begin $((clock += 100)) "$1" > /dev/null
  for _ in $(seq 10); do "$ANDROMEDA" swipe-test update $((clock += 16)) "$2" "$3" > /dev/null; done
  "$ANDROMEDA" swipe-test end $((clock += 16)) 0 > /dev/null
  "$ANDROMEDA" settle > /dev/null
}
pinch() { # <scale> reached in five even steps
  "$ANDROMEDA" pinch-test begin $((clock += 100)) 4 > /dev/null
  for step in 1 2 3 4 5; do
    "$ANDROMEDA" pinch-test update $((clock += 16)) "$(jq -n "1 + ($1 - 1) * $step / 5")" > /dev/null
  done
  "$ANDROMEDA" pinch-test end $((clock += 16)) 0 > /dev/null
  "$ANDROMEDA" settle > /dev/null
}
workspace() { "$ANDROMEDA" workspaces --json | jq -r '.[] | select(.output == "HEADLESS-1" and .active) | .index'; }
overview() { "$ANDROMEDA" swipe-test update 0 0 0 --json | jq -r '.overview'; }
expect() { [[ $2 == "$3" ]] || { echo "$1: got '$2', expected '$3'"; exit 1; }; }
expect_runs() {
  for _ in $(seq 40); do
    [[ $(tr -d '\n' < "$RUNS") == "$2" ]] && return 0
    sleep 0.05
  done
  echo "$1: ran '$(tr -d '\n' < "$RUNS")', expected '$2'"
  exit 1
}

: > "$RUNS"
cat >> "$ANDROMEDA_CONFIG" <<EOF2
[output."HEADLESS-1"]
workspaces = 4
workspace_axis = "vertical"
[animation]
enabled = false
EOF2
"$ANDROMEDA" msg config-reload > /dev/null
"$ANDROMEDA" settle > /dev/null

# Nothing chosen: three fingers up change workspaces, four up open the overview, four sideways do nothing.
swipe 3 0 -40
expect "three fingers up" "$(workspace)" 2
swipe 4 -40 0
expect "four fingers sideways" "$(workspace) $(overview)" "2 false"
swipe 4 0 -40
expect "four fingers up" "$(overview)" true
swipe 4 0 40
expect "four fingers down" "$(overview)" false

cat >> "$ANDROMEDA_CONFIG" <<EOF2
[gestures.three_horizontal]
use = "workspaces"
[gestures.three_vertical]
use = "overview"
[gestures.four_horizontal]
use = "actions"
left = "workspace-next"
right = "workspace-switch:1"
[gestures.four_vertical]
use = "actions"
up = "spawn:echo u >> $RUNS"
down = "spawn:echo d >> $RUNS"
repeat = true
[gestures.four_pinch]
use = "actions"
in = "workspace-switch:4"
EOF2
"$ANDROMEDA" msg config-reload > /dev/null

swipe 3 -40 0
expect "three fingers sideways as workspaces" "$(workspace)" 3
swipe 3 0 -40
expect "three fingers up as the overview" "$(overview)" true
swipe 3 0 40
expect "three fingers down as the overview" "$(overview)" false
swipe 4 40 0
expect "four fingers right as an action" "$(workspace)" 1
swipe 4 -40 0
expect "a long swipe runs its action once" "$(workspace)" 2
# 140 px up: the first run at 60, then one per 40.
swipe 4 0 -14
expect_runs "four fingers up" uuu
swipe 4 0 6
expect_runs "four fingers down" uuud
pinch 0.7
expect "a pinch in as an action" "$(workspace) $(overview)" "4 false"
pinch 1.6
expect "a pinch out with no action" "$(workspace) $(overview)" "4 false"

# From a settings app, over what the file says.
"$DESKTOP" settings-set gestures.four_horizontal.use none
"$DESKTOP" settings-set gestures.four_pinch.use overview
for _ in $(seq 40); do
  [[ $("$DESKTOP" settings-state | grep '^gestures.four_pinch.use=') == *=overview* ]] && break
  sleep 0.1
done
grep -q four_pinch "$SAVED" || { echo "settings.toml lacks the gesture:"; sed 's/^/  | /' "$SAVED"; exit 1; }
swipe 4 40 0
expect "four fingers right as nothing" "$(workspace)" 4
pinch 0.5
expect "a pinch in as the overview" "$(overview)" true
pinch 1.5
expect "a pinch out closes it" "$(overview)" false
"$DESKTOP" settings-set gestures.four_horizontal.use ""
for _ in $(seq 40); do
  [[ $("$DESKTOP" settings-state | grep '^gestures.four_horizontal.use=') == *=actions* ]] && break
  sleep 0.1
done
swipe 4 40 0
expect "a cleared setting gives the file's gesture back" "$(workspace)" 1

echo "each gesture did what the config file, then the settings app, said"
