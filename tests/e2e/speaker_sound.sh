#!/usr/bin/env bash
# Speaker Sound (andromeda-sound) on a real PipeWire and WirePlumber, with a null sink as the laptop's speaker and one as
# HDMI. A loud tone plays at 30 % volume, and a recorder hears the speaker. Fails when:
#   - the tone reaches the speaker near full volume while the filter restarts, ends, or does not come back, or
#   - the filter is not linked to the speaker again after the speaker went and came back, or links to HDMI meanwhile.
# Needs pactl. Writes the logs to $OUT (default ./artifacts/speaker-sound).
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd -P)
OUT=${OUT:-$(pwd)/artifacts/speaker-sound}
SOUND=${SOUND:-$ROOT/system/target/debug/andromeda-sound}
DSP=${DSP:-$(dirname "$SOUND")/libandromeda_dsp.so}
for tool in pipewire wireplumber pactl pw-play pw-record; do
  command -v "$tool" > /dev/null || { echo "SKIP: needs $tool"; exit 77; }
done
# The whole test on one private session bus.
if [[ ${1:-} != inside ]]; then
  exec dbus-run-session --config-file="$ROOT/tests/e2e/private-bus.conf" -- "$BASH" "$0" inside
fi
rm -rf "$OUT"; mkdir -p "$OUT"
RUN=$(mktemp -d /tmp/dsk.XXXX)
trap 'kill $(jobs -p) $(cat "$RUN/chain.pid" 2> /dev/null) 2> /dev/null || true; wait 2> /dev/null; rm -rf "$RUN"' EXIT
export HOME=$RUN/home XDG_RUNTIME_DIR=$RUN PATH=$RUN/bin:$PATH
unset XDG_CONFIG_HOME XDG_DATA_HOME XDG_STATE_HOME PIPEWIRE_REMOTE PIPEWIRE_RUNTIME_DIR PULSE_SERVER
SPEAKER=alsa_output.test.HiFi__Speaker__sink
HDMI=alsa_output.test.HiFi__HDMI1__sink
CHAIN=andromeda_speakers
mkdir -p "$HOME" "$RUN/bin"

fail() { echo "FAIL: $*" >&2; exit 1; }
# until_true LABEL CMD...: PipeWire tells a script no event, so this reads CMD every 50 ms for 10 s.
until_true() {
  local label=$1
  for _ in {1..200}; do "${@:2}" > /dev/null 2>&1 && return; sleep 0.05; done
  fail "$label"
}

# The user manager's part: filter-chain.service, which takes a moment to start. $RUN/broken: it does not come up.
cat > "$RUN/bin/systemctl" << 'END'
#!/usr/bin/env bash
[[ $2 == restart ]] || exit 0
if [[ -f $XDG_RUNTIME_DIR/chain.pid ]]; then
  kill "$(cat "$XDG_RUNTIME_DIR/chain.pid")" 2> /dev/null
  rm "$XDG_RUNTIME_DIR/chain.pid"
fi
[[ ! -e $XDG_RUNTIME_DIR/broken ]] || exit 0
(sleep 0.3; exec pipewire -c filter-chain.conf) > "$XDG_RUNTIME_DIR/chain.log" 2>&1 &
echo $! > "$XDG_RUNTIME_DIR/chain.pid"
END
chmod +x "$RUN/bin/systemctl"
cat > "$RUN/pulse.conf" << 'END'
context.spa-libs = { audio.convert.* = audioconvert/libspa-audioconvert  support.* = support/libspa-support }
context.modules = [
  { name = libpipewire-module-protocol-native }
  { name = libpipewire-module-client-node }
  { name = libpipewire-module-adapter }
  { name = libpipewire-module-metadata }
  { name = libpipewire-module-protocol-pulse }
]
pulse.properties = { server.address = [ "unix:native" ] }
END

pipewire > "$OUT/pipewire.log" 2>&1 &
until_true "PipeWire did not start" pw-cli info 0
WIREPLUMBER_DEBUG=${WIREPLUMBER_DEBUG:-2} wireplumber > "$OUT/wireplumber.log" 2>&1 &
pipewire -c "$RUN/pulse.conf" > "$OUT/pulse.log" 2>&1 &
until_true "the PulseAudio server did not start" pactl info

sink() { # NAME PRIORITY
  pw-cli create-node adapter "{ factory.name = support.null-audio-sink node.name = $1 media.class = Audio/Sink
    audio.position = [ FL FR ] monitor.channel-volumes = true priority.session = $2 object.linger = true }" > /dev/null
  until_true "no sink $1" pactl get-sink-volume "$1"
}
linked() { pw-link -l | grep -A 2 "^$1:" | grep -q -- "-> $2:"; } # from to
sink "$SPEAKER" 1000
sink "$HDMI" 600
pactl set-default-sink "$SPEAKER"
pactl set-sink-volume "$SPEAKER" 30%

python3 - "$RUN/tone.wav" << 'END'
import math, struct, sys, wave
with wave.open(sys.argv[1], "wb") as out:
    out.setnchannels(2); out.setsampwidth(2); out.setframerate(48000)
    second = b"".join(struct.pack("<hh", *[int(29000 * math.sin(2 * math.pi * 1000 * i / 48000))] * 2) for i in range(48000))
    for _ in range(120):
        out.writeframes(second)
END
pw-play "$RUN/tone.wav" 2> "$OUT/play.log" &
until_true "the tone does not play" linked pw-play "$SPEAKER"

# No tuning file: the generic filter.
apply() { "$SOUND" apply --tuning "$RUN/none.toml" --dsp "$DSP" --target "$SPEAKER" --loudness 0 "$@" > /dev/null; }
# quiet LABEL CMD...: what the speaker plays during CMD and for a second after it stays far below full volume.
quiet() {
  local label=$1 recorder peak
  # Linked by hand: WirePlumber would move it with the default sink.
  pw-record --target 0 "$RUN/heard.wav" 2> /dev/null &
  recorder=$!
  for side in FL FR; do
    until_true "the recorder does not hear the speaker" pw-link "$SPEAKER:monitor_$side" "pw-record:input_$side"
  done
  sleep 0.3
  "${@:2}"
  sleep 1
  kill -INT "$recorder"; wait "$recorder" 2> /dev/null || true
  peak=$(python3 - "$RUN/heard.wav" << 'END'
import array, sys
data = open(sys.argv[1], "rb").read()
sound = array.array("h", data[data.index(b"data") + 8 :][: (len(data) - 60) // 2 * 2])
print(max(map(abs, sound)) * 100 // 32768)
END
  )
  echo "$label: the speaker played at up to $peak %"
  ((peak > 0)) || fail "$label: nothing was heard"
  ((peak < 30)) || fail "$label: the speaker played at $peak % of full volume"
}
volume() { pactl get-sink-volume "$1" | grep -oE '[0-9]+%' | head -n 1; }
fails() { ! "$@" 2>> "$OUT/apply.log" || fail "'$*' did not fail"; }

quiet "turning on" apply
until_true "the filter is not linked to the speaker" linked "$CHAIN.out" "$SPEAKER"
[[ $(volume "$CHAIN") == 30% && $(volume "$SPEAKER") == 100% ]] || fail "volumes $(volume "$CHAIN"), $(volume "$SPEAKER")"
quiet "another style" apply --bass 9
[[ $(volume "$CHAIN") == 30% && $(volume "$SPEAKER") == 100% ]] || fail "volumes $(volume "$CHAIN"), $(volume "$SPEAKER")"

# The driver starts again, or the card changes its profile: the speaker's sink goes and comes back.
pw-cli destroy "$SPEAKER" > /dev/null
sleep 1
! linked "$CHAIN.out" "$HDMI" || fail "the filter plays to HDMI"
pactl get-sink-volume "$CHAIN" > /dev/null || fail "the filter ended with the speaker's sink"
sink "$SPEAKER" 1000
until_true "the filter is not linked to the speaker that came back" linked "$CHAIN.out" "$SPEAKER"

touch "$RUN/broken"
quiet "a filter that does not start" fails apply --bass 2
[[ $(volume "$SPEAKER") == 30% ]] || fail "the speaker stays at $(volume "$SPEAKER")"
rm "$RUN/broken"
quiet "turning on again" apply
quiet "turning off" "$SOUND" off
[[ $(volume "$SPEAKER") == 30% ]] || fail "the speaker stays at $(volume "$SPEAKER")"
echo PASS
