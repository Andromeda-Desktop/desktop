#!/bin/sh
# Runs "$@" against a private PipeWire and WirePlumber with one stand-in sound card, on a private bus that starts no
# services. The session's own sound is not reached.
set -eu

if [ -z "${PRIVATE_PIPEWIRE:-}" ]; then
  dir=$(mktemp -d "${TMPDIR:-/tmp}/private-pipewire.XXXXXX")
  trap 'rm -rf "$dir"' EXIT
  mkdir -m 700 "$dir/run"
  cat >"$dir/bus.conf" <<EOF
<busconfig>
  <type>session</type>
  <listen>unix:tmpdir=$dir/run</listen>
  <auth>EXTERNAL</auth>
  <policy context="default">
    <allow send_destination="*" eavesdrop="true"/>
    <allow eavesdrop="true"/>
    <allow own="*"/>
  </policy>
</busconfig>
EOF
  PRIVATE_PIPEWIRE=$dir dbus-run-session --config-file="$dir/bus.conf" -- sh "$0" "$@"
  exit
fi

dir=$PRIVATE_PIPEWIRE
export XDG_RUNTIME_DIR="$dir/run" XDG_CONFIG_HOME="$dir/config" XDG_STATE_HOME="$dir/state" XDG_DATA_HOME="$dir/data"
export DBUS_SYSTEM_BUS_ADDRESS="unix:path=$dir/run/no-system-bus"
unset PIPEWIRE_REMOTE PIPEWIRE_RUNTIME_DIR PIPEWIRE_CONFIG_DIR WIREPLUMBER_CONFIG_DIR PULSE_SERVER PULSE_RUNTIME_PATH
mkdir -p "$dir/config/pipewire/pipewire.conf.d" "$dir/config/wireplumber/wireplumber.conf.d" "$dir/state" "$dir/data"

cat >"$dir/config/wireplumber/wireplumber.conf.d/90-private.conf" <<'EOF'
wireplumber.profiles = {
  main = {
    monitor.alsa = disabled
    monitor.alsa-midi = disabled
    monitor.bluez = disabled
    monitor.bluez-midi = disabled
    monitor.v4l2 = disabled
    monitor.libcamera = disabled
    support.reserve-device = disabled
    support.portal-permissionstore = disabled
  }
}
EOF
# WirePlumber takes the loopback's sink for a sound card's output by its factory name.
cat >"$dir/config/pipewire/pipewire.conf.d/90-card.conf" <<'EOF'
context.objects = [
  { factory = adapter
    args = { factory.name = support.null-audio-sink node.name = "private-wire" media.class = "Audio/Sink"
             audio.position = [ FL FR ] object.linger = true priority.session = 1 } }
]
context.modules = [
  { name = libpipewire-module-loopback
    args = {
      capture.props = { media.class = "Audio/Sink" node.name = "private-card" factory.name = "api.alsa.pcm.sink"
                        audio.position = [ FL FR ] priority.session = 2000 }
      playback.props = { node.name = "private-card-out" node.passive = true target.object = "private-wire"
                         audio.position = [ FL FR ] stream.dont-remix = true }
    } }
]
EOF

# Stops the running WirePlumber, when there is one, and starts another.
cat >"$dir/restart-wireplumber" <<'EOF'
dir=$PRIVATE_PIPEWIRE
if [ -f "$dir/wireplumber.pid" ]; then
  pid=$(cat "$dir/wireplumber.pid")
  kill "$pid"
  while kill -0 "$pid" 2>/dev/null; do sleep 0.05; done
fi
wireplumber >>"$dir/wireplumber.log" 2>&1 </dev/null &
echo $! >"$dir/wireplumber.pid"
EOF

pipewire >"$dir/pipewire.log" 2>&1 &
pipewire_pid=$!
trap 'kill "$pipewire_pid" $(cat "$dir/wireplumber.pid" 2>/dev/null) 2>/dev/null || true' EXIT
timeout 10 sh -c 'while [ ! -S "$XDG_RUNTIME_DIR/pipewire-0" ]; do sleep 0.05; done'
sh "$dir/restart-wireplumber"
"$@"
