#!/usr/bin/env bash
# Throwaway, never for next: compositor harness checks on GitHub, and a picture of the large pointer in the log.
set -uo pipefail
cd "$(dirname "$0")/../../compositor"
meson compile -C build-debug andromeda harness-clients > /tmp/hc.log 2>&1 || { tail -60 /tmp/hc.log; exit 1; }
rm -f /tmp/shake*
cat > tests/harness/checks/input/shake_picture.sh <<'EOF'
#!/usr/bin/env bash
# harness: xcursor-theme=true
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"
printf '\n[colors]\nbackdrop = "#5A7FA8FF"\n' >> "$ANDROMEDA_CONFIG"
"$ANDROMEDA" msg config-reload > /dev/null
foot --config=/dev/null --title=page sh -c 'for i in $(seq 60); do echo "the quick brown fox jumps over the lazy dog $i"; done; sleep 60' > /dev/null 2>&1 &
sleep 2 # real time: the window draws
args=(); for ((l = 0; l < 30; l++)); do for at in 60 120 180 240 300; do x=$((l % 2 == 0 ? 400 + at : 700 - at)); args+=(move $x 360 pause 20); done; done
"$ANDROMEDA_POINTER_CLIENT" 1280 720 "${args[@]}" > /dev/null 2>&1 &
sleep 0.4 # real time: the shake is felt
for n in 1 2 3 4 5 6 7 8 9 10 11 12; do timeout 5 grim "/tmp/shake$n.png"; "$ANDROMEDA" cursor-state --json | jq -c '.ok.magnification // .magnification'; sleep 0.1; done
magick /tmp/shake{3,5,7,12}.png -crop 700x300+300+210 +repage -append -quality 80 /tmp/shake.jpg
EOF
chmod +x tests/harness/checks/input/shake_picture.sh
timeout -k 10 600 bash tests/harness/check.sh ./build-debug/andromeda input/shake effect/screen_cursor 760_zoom -v -j 3 > /tmp/checks.log 2>&1 < /dev/null
rc=$?
tail -n 60 /tmp/checks.log | cut -c 1-300
echo "CHECKS EXIT $rc"
[ -f /tmp/shake.jpg ] && echo "PICTURE Shake|$(base64 -w0 /tmp/shake.jpg)"
exit 1
