#!/usr/bin/env bash
# Screen recording saves an H.264 MP4 with the computer's sound. ANDROMEDA_RECORD_TEST_SOURCE stands in for the
# ScreenCast portal stream. With no PipeWire in the sandbox, `andromeda-shell msg screen-record-toggle` still records,
# with a silent sound track. Then a private PipeWire and WirePlumber start with a null sink as the default output playing
# a 440 Hz tone, and the second recording must carry H.264 video plus sound (AAC, or Opus without fdkaacenc) of about the
# recorded length whose loudness shows the tone was captured from the sink's monitor. Writes probe-silent.txt, probe.txt,
# volume.txt and both recordings to $OUT (default ./artifacts/screen-record).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/screen-record}
source "$(dirname "$0")/lib.sh"
boot_headless 1
export ANDROMEDA_RECORD_TEST_SOURCE=1
# A Videos dir whose name has quotes and spaces: the file path must reach filesink as a value, never parsed text.
mkdir -p "$RUNTIME/home/.config"
printf 'XDG_VIDEOS_DIR="$HOME/My \\"Clips\\""\n' > "$RUNTIME/home/.config/user-dirs.dirs"
rm -f "$OUT"/*.mp4 "$OUT"/*.txt

with_noctalia '
  fail() { echo "FAIL: $*" >&2; exit 1; }
  # record NAME: a 3 s recording copied to $OUT/NAME.mp4.
  record() {
    local saved running
    running=$(grep -c "microphone .*computer.s sound" "$OUT/noctalia.log" || true)
    [[ $("$NOCTALIA" msg screen-record-toggle) == ok ]] || fail "recording did not start"
    [[ $("$NOCTALIA" msg screen-record-status) == on ]] || fail "status not on"
    # The first one also indexes the plugins of GStreamer.
    began() { [[ $(grep -c "microphone .*computer.s sound" "$OUT/noctalia.log") -gt $running ]]; }
    poll_for 20 began || fail "no first picture"
    sleep 3 # real time: the recorded length
    saved=$(grep -c "recording saved to" "$OUT/noctalia.log" || true)
    [[ $("$NOCTALIA" msg screen-record-toggle) == ok ]] || fail "recording did not stop"
    saved_grew() { [[ $(grep -c "recording saved to" "$OUT/noctalia.log") -gt $saved ]]; }
    poll_for 5 saved_grew || fail "not saved: $(grep -i record "$OUT/noctalia.log")"
    cp "$(sed -n "s/.*recording saved to //p" "$OUT/noctalia.log" | tail -1)" "$OUT/$1.mp4"
  }

  record silent
  grep -q "recording without the computer.s sound" "$OUT/noctalia.log" || fail "nothing says that PipeWire is missing"

  # The real BlueZ is on the system bus: a bluez monitor here takes headphones from the real WirePlumber.
  mkdir -p "$RUNTIME/pw-config/wireplumber/wireplumber.conf.d"
  cat > "$RUNTIME/pw-config/wireplumber/wireplumber.conf.d/90-e2e.conf" << CONF
wireplumber.profiles = { main = { monitor.alsa = disabled, monitor.alsa-midi = disabled, monitor.bluez = disabled,
  monitor.bluez-midi = disabled, monitor.v4l2 = disabled, monitor.libcamera = disabled } }
CONF
  XDG_CONFIG_HOME=$RUNTIME/pw-config pipewire > "$OUT/pipewire.log" 2>&1 &
  poll_for 5 test -S "$RUNTIME/pipewire-0" || true
  XDG_CONFIG_HOME=$RUNTIME/pw-config wireplumber > "$OUT/wireplumber.log" 2>&1 &
  sleep 1 # real time: WirePlumber connects and loads its policy
  pw-cli create-node adapter "{ factory.name=support.null-audio-sink node.name=e2e-sink media.class=Audio/Sink object.linger=true audio.position=[FL FR] }" > /dev/null
  sink_up() { wpctl status 2>/dev/null | grep -q e2e-sink; }
  poll_for 5 sink_up || true
  sink=$(pw-cli ls Node | awk "/^\tid / {id = \$2} /node.name = \"e2e-sink\"/ {print id}" | tr -d ,)
  wpctl set-default "$sink"
  ffmpeg -v error -f lavfi -i "sine=frequency=440:duration=30" -ac 2 "$RUNTIME/tone.wav"
  pw-play --target e2e-sink "$RUNTIME/tone.wav" &
  sleep 0.5 # real time: the tone reaches the sink

  record recording
'
ffprobe -v error -show_entries stream=codec_name -of default=nw=1 "$OUT/silent.mp4" | tee "$OUT/probe-silent.txt"
grep -qx "codec_name=h264" "$OUT/probe-silent.txt" || { echo "FAIL: no H.264 without PipeWire"; exit 1; }
ffprobe -v error -show_entries stream=codec_name,width,height:format=duration -of default=nw=1 \
  "$OUT/recording.mp4" | tee "$OUT/probe.txt"
grep -qx "codec_name=h264" "$OUT/probe.txt" || { echo "FAIL: not H.264"; exit 1; }
grep -qxE "codec_name=(aac|opus)" "$OUT/probe.txt" || { echo "FAIL: no sound"; exit 1; }
duration=$(sed -n "s/^duration=//p" "$OUT/probe.txt")
awk -v d="$duration" 'BEGIN {exit !(d >= 2.0 && d <= 5.0)}' || { echo "FAIL: duration $duration s"; exit 1; }
ffmpeg -hide_banner -i "$OUT/recording.mp4" -map 0:a -af volumedetect -f null - 2>&1 | grep -E "mean_volume|max_volume" \
  | tee "$OUT/volume.txt"
mean=$(sed -n "s/.*mean_volume: \(-\?[0-9.]*\) dB/\1/p" "$OUT/volume.txt")
awk -v m="$mean" 'BEGIN {exit !(m > -30)}' || { echo "FAIL: audio is silent (mean $mean dB)"; exit 1; }
echo "PASS; artifacts: $OUT"
