#!/usr/bin/env bash
# Quick Look over D-Bus: ShowFile on org.gnome.NautilusPreviewer2 opens an `andromeda-preview` window for a PNG,
# a PDF, a code file, a zip (listed by andromeda-fileops), a file with no preview, an H.264 MP4 and a tagged FLAC;
# Escape removes it. Fails when no preview window maps, a file is not decoded and shown
# ("shown <kind>" in the previewer log) within 5 s, the FLAC has no PipeWire stream, or the window stays after Escape.
# k pauses and resumes the MP4; ANDROMEDA_PREVIEW_MEDIA=sw plays it again on the software path.
# Writes preview-{png,pdf,rs,zip,bin,ttf,dir,mp4,flac,odt,mp4-sw}.png and preview.log to $OUT (default ./artifacts/preview-show).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/preview-show}
PREVIEW=${PREVIEW:-$(cd "$(dirname "$0")/../.." && pwd)/andromeda-preview/build-debug/andromeda-preview}
PREVIEW_HELPER=${PREVIEW_HELPER:-$(cd "$(dirname "$0")/../.." && pwd)/andromeda-preview/build-debug/andromeda-preview-helper}
FILEOPS=${FILEOPS:-$(cd "$(dirname "$0")/../.." && pwd)/system/target/debug/andromeda-fileops}
source "$(dirname "$0")/lib.sh"
boot_headless 1
# SCALE=2: a 2560x1440 mode at scale 2, pixels 1:1 with the mockup rendered at device scale 2.
if [[ ${SCALE:-1} == 2 ]]; then
  printf '\n[output.HEADLESS-1]\nmode = "2560x1440@60"\nscale = 2\n' >> "$RUNTIME/andromeda.toml"
fi

# A tiled configure dictates the window size; test the size the preview itself requests.
printf '\n[[window_rule]]\nmatch.app_id = "^andromeda-preview$"\ndefault_floating = true\n' >> "$RUNTIME/andromeda.toml"
run "$ANDROMEDA" msg config-reload > /dev/null
host_pipewire=${PIPEWIRE_RUNTIME_DIR:-${XDG_RUNTIME_DIR:-/run/user/$UID}}/pipewire-0
export PIPEWIRE_RUNTIME_DIR=$RUNTIME
if [[ -S $host_pipewire ]]; then
  ln -s "$host_pipewire" "$RUNTIME/pipewire-0"
else
  mkdir -p "$RUNTIME/home/.config/pipewire/pipewire.conf.d"
  cat > "$RUNTIME/home/.config/pipewire/pipewire.conf.d/90-e2e.conf" <<'CONF'
context.objects = [ { factory = adapter args = { factory.name = support.null-audio-sink node.name = e2e-sink
  media.class = Audio/Sink audio.position = [ FL FR ] } } ]
CONF
  spawn env DBUS_SESSION_BUS_ADDRESS="$BUS_ADDRESS" DBUS_SYSTEM_BUS_ADDRESS="$BUS_ADDRESS" pipewire > "$OUT/pipewire.log" 2>&1
  wait_for "PipeWire did not start" test -S "$RUNTIME/pipewire-0"
  spawn env DBUS_SESSION_BUS_ADDRESS="$BUS_ADDRESS" DBUS_SYSTEM_BUS_ADDRESS="$BUS_ADDRESS" wireplumber --profile=policy \
    > "$OUT/wireplumber.log" 2>&1
  poll_for 10 run wpctl inspect @DEFAULT_AUDIO_SINK@ > /dev/null 2>&1 || { echo "FAIL: no default PipeWire sink"; exit 1; }
fi
mkdir -p "$RUNTIME/files"
magick -size 800x500 gradient:'#5147e5'-'#f5f5f7' "$RUNTIME/files/sample.png"
magick -size 595x842 -pointsize 48 xc:white -annotate +72+144 'Page 1' xc:white -annotate +72+144 'Page 2' \
  xc:white -annotate +72+144 'Page 3' "$RUNTIME/files/sample.pdf"
# With a quiet AAC track: pause and resume run against the audio clock.
ffmpeg -loglevel error -f lavfi -i testsrc2=size=640x360:rate=30 -f lavfi -i 'sine=frequency=330,volume=0.05' -t 10 \
  -c:v libx264 -pix_fmt yuv420p -c:a aac -shortest "$RUNTIME/files/sample.mp4"
ffmpeg -loglevel error -f lavfi -i 'sine=frequency=440:duration=5,volume=0.05' -metadata title=Tone \
  -metadata artist=Tester -c:a flac "$RUNTIME/files/sample.flac"
printf '// Quick Look\nfn main() {\n    let n = 42; /* answer */\n    println!("hello from quick look");\n}\n' \
  > "$RUNTIME/files/sample.rs"
# An archive (listed by andromeda-fileops ListArchive) and a type with no preview.
mkdir -p "$RUNTIME/zipsrc/docs"
printf 'notes' > "$RUNTIME/zipsrc/docs/notes.txt"; printf 'readme' > "$RUNTIME/zipsrc/README"
(cd "$RUNTIME/zipsrc" && python3 -I -m zipfile -c "$RUNTIME/files/sample.zip" docs README)
head -c 4096 /dev/urandom > "$RUNTIME/files/sample.bin"
# A font (the specimen runs FreeType in the helper) and a folder (count, size, newest items).
cp "$(fc-match -f '%{file}' 'sans:fontformat=TrueType')" "$RUNTIME/files/sample.ttf"
cp -r "$RUNTIME/zipsrc" "$RUNTIME/files/sample.dir"
# An ODF text document: LibreOffice converts it to PDF pages (skipped when soffice is not installed).
python3 -I - "$RUNTIME/files/sample.odt" <<'PY'
import sys, zipfile
with zipfile.ZipFile(sys.argv[1], "w") as z:
    z.writestr(zipfile.ZipInfo("mimetype"), "application/vnd.oasis.opendocument.text")
    z.writestr("META-INF/manifest.xml", '<?xml version="1.0"?><manifest:manifest xmlns:manifest="urn:oasis:names:tc:opendocument:xmlns:manifest:1.0" manifest:version="1.2"><manifest:file-entry manifest:full-path="/" manifest:media-type="application/vnd.oasis.opendocument.text"/><manifest:file-entry manifest:full-path="content.xml" manifest:media-type="text/xml"/></manifest:manifest>')
    z.writestr("content.xml", '<?xml version="1.0"?><office:document-content xmlns:office="urn:oasis:names:tc:opendocument:xmlns:office:1.0" xmlns:text="urn:oasis:names:tc:opendocument:xmlns:text:1.0" office:version="1.2"><office:body><office:text><text:p>Hello from Quick Look</text:p></office:text></office:body></office:document-content>')
PY

with_noctalia '
  WAIT_S=5
  previews() { "$ANDROMEDA" windows --json | jq "[.[] | select(.app_id == \"andromeda-preview\")] | length"; }
  call() { gdbus call --session --dest org.gnome.NautilusPreviewer --object-path /org/gnome/NautilusPreviewer \
    --method org.gnome.NautilusPreviewer2.$1 "${@:2}" > /dev/null; }
  '"$FILEOPS"' > "$OUT/fileops.log" 2>&1 &
  GST_DEBUG=va*:4 XDG_CACHE_HOME='"$RUNTIME"'/cache ANDROMEDA_PREVIEW_HELPER='"$PREVIEW_HELPER"' '"$PREVIEW"' > "$OUT/preview.log" 2>&1 &
  previewer=$!
  wait_for "previewer did not take its bus name" eval "gdbus introspect --session --dest org.gnome.NautilusPreviewer --object-path /org/gnome/NautilusPreviewer > /dev/null 2>&1"
  shown() { grep -c "shown $1" "$OUT/preview.log" || true; }
  # Playback shows 10 different pictures. The window reuses at most 8 idle frame buffers plus those on screen, so a
  # compositor that kept the first pixels of each buffer would show fewer.
  playing() {
    : > "$OUT/sums"
    for _ in $(seq 300); do
      grim - | sha1sum >> "$OUT/sums"
      (( $(sort -u "$OUT/sums" | wc -l) >= 10 )) && { rm -f "$OUT/sums"; return 0; }
    done
    echo "FAIL: the $1 video showed $(sort -u "$OUT/sums" | wc -l) pictures"; exit 1
  }
  # One keyboard for the whole run: a wtype per key alone adds and removes the device, and keys get dropped.
  wtype -s 3600000 &
  for pair in png:image pdf:pdf rs:text zip:"archive [0-9]* entries" bin:"unsupported" ttf:"font" dir:"folder 2 items" \
      mp4:video flac:"audio Tone"; do
    kind=${pair%%:*} what=${pair##*:}
    call ShowFile "file://$RUNTIME/files/sample.$kind" "" false
    wait_for "no preview window for $kind" eval "(( \$(previews) == 1 ))"
    wait_for "$kind was not decoded and shown" eval "(( \$(shown \"$what\") >= 1 ))"
    if [[ $kind == png || $kind == pdf ]]; then
      dims=$("$ANDROMEDA" windows --json | jq -r "[.[] | select(.app_id == \"andromeda-preview\")][0] | [.w, .h] | @tsv")
      if [[ $kind == png ]]; then
        read -r w h <<< "$dims"
        (( w * 5 >= h * 6 )) || { echo "FAIL: landscape photo opened in ${w}x${h}"; exit 1; }
        first_dims=$dims
      else
        [[ $dims == "$first_dims" ]] || { echo "FAIL: navigating to a PDF resized Quick Look"; exit 1; }
      fi
    fi
    grim "$OUT/preview-$kind.png"
    if [[ $kind == mp4 ]]; then
      wtype k
      wait_for "k did not pause the video" eval "grep -q \"playback paused\" \"$OUT/preview.log\""
      wtype k
      wait_for "k did not resume the video" eval "grep -q \"playback playing\" \"$OUT/preview.log\""
      playing dmabuf
    fi
  done
  wait_for "no waveform for the FLAC" eval "grep -q \"waveform [0-9]* bars\" \"$OUT/preview.log\""
  grim "$OUT/preview-flac.png"
  # grep reads all of pw-dump: under pipefail, grep -q exits at the match and the SIGPIPE to pw-dump fails the check.
  wait_for "no PipeWire stream for the FLAC" eval "pw-dump 2>/dev/null | grep \"\\\"Quick Look\\\"\" > /dev/null"

  if command -v soffice > /dev/null; then
    call ShowFile "file://$RUNTIME/files/sample.odt" "" false
    # A cold LibreOffice start takes seconds: up to 60 s.
    poll_for 60 grep -q "sample.odt converted" "$OUT/preview.log" || true
    grep -q "sample.odt converted ok in" "$OUT/preview.log" || { echo "FAIL: the ODT was not converted"; exit 1; }
    wait_for "the converted ODT was not shown" eval "(( \$(shown \"pdf page 1 of\") >= 2 ))"
    grim "$OUT/preview-odt.png"
  else
    echo "SKIP odt: soffice is not installed"
  fi

  # The helper log names the decoder; a host without VA-API decodes in software.
  grep -o "vah264dec" "$OUT/preview.log" | head -n 1 || echo "decoder: software"
  wtype -k Escape
  wait_for "preview window stayed after Escape" eval "(( \$(previews) == 0 ))"

  # The software path (wl_shm frames), the one the window falls back to when the compositor refuses a dmabuf.
  kill "$previewer"; wait "$previewer" || true
  ANDROMEDA_PREVIEW_MEDIA=sw ANDROMEDA_PREVIEW_HELPER='"$PREVIEW_HELPER"' '"$PREVIEW"' > "$OUT/preview-sw.log" 2>&1 &
  previewer=$!
  wait_for "software previewer did not take its bus name" eval "gdbus introspect --session --dest org.gnome.NautilusPreviewer --object-path /org/gnome/NautilusPreviewer > /dev/null 2>&1"
  call ShowFile "file://$RUNTIME/files/sample.mp4" "" false
  wait_for "no software video frame" eval "grep -q \"shown video .* (software)\" \"$OUT/preview-sw.log\""
  grim "$OUT/preview-mp4-sw.png"
  playing software
  wtype -k Escape
  kill "$previewer"; wait "$previewer" || true
  echo PASS
'
