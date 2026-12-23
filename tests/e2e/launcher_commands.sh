#!/usr/bin/env bash
# Commands typed into search end to end, with a private PipeWire and its null sink: "volume 40" sets the volume with the
# sheet still open, so "volume 60%" after it does too; "dark mode on" flips its switch; "workspace 2" switches once the
# sheet has closed. Shots (value, switch) and noctalia.log go to $OUT (default ./artifacts/launcher-commands).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/launcher-commands}
source "$(dirname "$0")/lib.sh"
boot_headless 1

# PipeWire before the shell, off the real session bus; no monitor touches the machine's own devices.
mkdir -p "$RUNTIME/pw-config/wireplumber/wireplumber.conf.d"
cat > "$RUNTIME/pw-config/wireplumber/wireplumber.conf.d/90-e2e.conf" << 'CONF'
wireplumber.profiles = { main = { monitor.alsa = disabled, monitor.alsa-midi = disabled, monitor.bluez = disabled,
  monitor.bluez-midi = disabled, monitor.v4l2 = disabled, monitor.libcamera = disabled } }
CONF
run env -u DBUS_SESSION_BUS_ADDRESS XDG_CONFIG_HOME="$RUNTIME/pw-config" pipewire > "$OUT/pipewire.log" 2>&1 &
poll_for 5 test -S "$RUNTIME/pipewire-0" || true
run env -u DBUS_SESSION_BUS_ADDRESS XDG_CONFIG_HOME="$RUNTIME/pw-config" wireplumber > "$OUT/wireplumber.log" 2>&1 &
sleep 1 # real time: WirePlumber connects and loads its policy
run pw-cli create-node adapter "{ factory.name=support.null-audio-sink node.name=e2e-sink media.class=Audio/Sink object.linger=true audio.position=[FL FR] }" > /dev/null
sink_up() { run wpctl status 2> /dev/null | grep -q e2e-sink; }
poll_for 5 sink_up || { echo "the null sink did not appear" >&2; exit 1; }
sink=$(run pw-cli ls Node | awk "/^\tid / {id = \$2} /node.name = \"e2e-sink\"/ {print id}" | tr -d ,)
run wpctl set-default "$sink"

with_noctalia '
  WAIT_S=5
  conf=$HOME/.local/state/andromeda/shell/overrides.toml
  volume() { [[ $(wpctl get-volume @DEFAULT_AUDIO_SINK@) == "Volume: $1" ]]; }
  sheet() { "$ANDROMEDA" layers --json | jq -e "[.. | objects | select(.namespace? == \"andromeda-panel\" and .mapped == true)] | length > 0" > /dev/null; }
  active() { "$ANDROMEDA" workspaces --json | jq -r ".[] | select(.active) | .index"; }
  wtype -s 3600000 &
  # The shell follows the sink once it can set it by its own command.
  wait_for "the shell never found the sink" eval "[[ \$(\"$NOCTALIA\" msg volume-set 20%) == ok ]]"
  wait_for "the volume did not start at 20%" volume 0.20

  "$NOCTALIA" msg panel-open launcher "volume 40" > /dev/null
  settle_shell; grim "$OUT/value.png"
  wtype -k Return
  wait_for "\"volume 40\" did not set the volume: $(wpctl get-volume @DEFAULT_AUDIO_SINK@)" volume 0.40
  sheet || { echo "the sheet closed on a value" >&2; exit 1; }
  # The next value in the same trip.
  wtype -k BackSpace; wtype -k BackSpace; wtype "60%"
  settle_shell
  wtype -k Return
  wait_for "\"volume 60%\" did not set the volume" volume 0.60

  "$NOCTALIA" msg panel-open launcher "dark mode on" > /dev/null
  settle_shell; grim "$OUT/switch.png"
  wtype -k Return
  wait_for "\"dark mode on\" did not turn it on" eval "grep -q \"^mode = \\\"dark\\\"\" \"$conf\""
  settle_shell
  wtype -k Return
  settle_shell
  grep -q "^mode = \"dark\"" "$conf" || { echo "a second Enter turned it off again" >&2; exit 1; }
  "$NOCTALIA" msg panel-close > /dev/null

  # A window keeps workspace 1, so workspace 2 exists.
  foot --title=anchor sh -c "sleep 600" > /dev/null 2>&1 &
  wait_for "the window did not open" eval "\"$ANDROMEDA\" windows --json | jq -e \"any(.[]; .title == \\\"anchor\\\")\" > /dev/null"
  [[ $(active) == 1 ]] || { echo "started on workspace $(active)" >&2; exit 1; }
  "$NOCTALIA" msg panel-open launcher "workspace 2" > /dev/null
  settle_shell
  wtype -k Return
  wait_for "\"workspace 2\" did not switch" eval "[[ \$(active) == 2 ]]"
'
echo "PASS; artifacts: $OUT"
