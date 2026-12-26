#!/usr/bin/env bash
# Player: the words of the playing song.
# Fails when:
#   - a .lrc file beside the song is not shown, or the sung line does not follow the song,
#   - a press on a line does not go there, or "Off time?" does not move the words and keep that for the song,
#   - the site of lyrics is asked before the person says so, is not asked with title, artist, album and length, or is
#     asked again for a song it answered,
#   - a .lrc file dropped on the window does not become the words of the playing song, or is not kept,
#   - no words, no answer or "ask later" are not told apart.
# The site is a stand-in on this machine. Writes the logs and the pictures 1-words.png, 2-ask.png and 3-found.png to
# $OUT (default ./artifacts/player-lyrics).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/player-lyrics}
source "$(dirname "$0")/lib.sh"
PLAYER=${PLAYER:-$ROOT/apps/player/build/andromeda-player}
APP=dev.andromeda.Player
HOME_DIR=$RUNTIME/home
MUSIC=$HOME_DIR/Music
STATE=$HOME_DIR/.local/state/andromeda/$APP/state.json
ASKED=$OUT/asked.txt
boot_headless 1
fail() { echo "FAIL: $*"; exit 1; }

mkdir -p "$MUSIC/Album" "$HOME_DIR/.config"
printf 'XDG_MUSIC_DIR="%s"\n' "$MUSIC" > "$HOME_DIR/.config/user-dirs.dirs"
n=0
for title in "Slow river" "Paper boats" "Third stall" "Long shade" "Closing time"; do
  n=$((n + 1))
  ffmpeg -y -loglevel error -f lavfi -i "sine=frequency=$((200 + n * 40)):duration=90" -c:a flac -metadata title="$title" \
    -metadata artist="Mina Rai" -metadata album="Blossom" -metadata track=$n "$MUSIC/Album/0$n.flac"
done
printf '[00:05.00]The kettle hums\n[00:20.00]A paper boat\n[00:35.00]नदी बिस्तारै बग्छ\n[00:50.00]The water knows\n' > "$MUSIC/Album/01.lrc"

cat > "$RUNTIME/site.py" << 'E2'
import http.server, json, sys, urllib.parse
class Site(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        url = urllib.parse.urlparse(self.path)
        asked = {k: v[0] for k, v in urllib.parse.parse_qs(url.query).items()}
        with open(sys.argv[2], "a") as log:
            log.write(json.dumps({"path": url.path, "agent": self.headers["User-Agent"], **asked}, sort_keys=True) + "\n")
        title = asked["track_name"]
        code, body = 404, {"code": 404}
        if title == "Paper boats":
            code, body = 200, {"trackName": title, "plainLyrics": "x", "syncedLyrics": "[00:03.00]Fold it once\n[00:40.00]Fold it twice"}
        elif url.path.endswith("search"):
            code, body = 200, []
        elif title == "Closing time":
            code = 429
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.end_headers()
        self.wfile.write(json.dumps(body).encode())
    def log_message(self, *_): pass
http.server.HTTPServer(("127.0.0.1", int(sys.argv[1])), Site).serve_forever()
E2
PORT=$((20000 + RANDOM % 20000))
: > "$ASKED"
ip link set lo up 2> /dev/null || true
python3 "$RUNTIME/site.py" "$PORT" "$ASKED" &
SITE=$!

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
WAIT_S=10
# What the app logged since the last mark.
MARK=0
clean_log() { sed 's/\x1b\[[0-9;]*m//g' "$OUT/player.log"; }
mark() { MARK=$(wc -l < "$OUT/player.log"); }
logged() { clean_log | tail -n "+$((MARK + 1))" | grep -qF "$1"; }
win() { run "$ANDROMEDA" windows --json | jq -c "[.. | objects | select(.app_id? == \"$APP\")][0] // empty"; }
prop() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d org.mpris.MediaPlayer2.andromeda.Player \
    -o /org/mpris/MediaPlayer2 -m "org.freedesktop.DBus.Properties.$1" org.mpris.MediaPlayer2.Player "${@:2}" 2> /dev/null
}
position() { prop Get Position | grep -oE '[0-9]{5,}|int64 [0-9]+' | grep -oE '[0-9]+$' | head -1; }
between() { local at; at=$(position); (( ${at:-0} >= $1 * 1000000 && ${at:-0} < $2 * 1000000 )); }
player() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d org.mpris.MediaPlayer2.andromeda.Player \
    -o /org/mpris/MediaPlayer2 -m "org.mpris.MediaPlayer2.$1" "${@:2}" > /dev/null
}
action() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Player \
    -m org.freedesktop.Application.ActivateAction "$1" "${2:-[]}" '{}' > /dev/null
}
title() { prop Get Metadata | grep -qF "'xesam:title': <'$1'>"; }
# Clicks at a place in the window: from the left, or from the right with a minus; the same from the top.
click() {
  local w x y
  w=$(win)
  x=$(jq "if $1 < 0 then .x + .w + ($1) else .x + $1 end | floor" <<< "$w")
  y=$(jq "if $2 < 0 then .y + .h + ($2) else .y + $2 end | floor" <<< "$w")
  run "$ROOT/compositor/build-debug/tests/pointer-client" "${POINTER_SIZE[@]}" move "$x" "$y" pause 150 press 272 pause 60 release 272 pause 100 > /dev/null
}
read -ra POINTER_SIZE <<< "$(run "$ANDROMEDA" outputs --json | jq -r '.. | objects | select(.logical? != null) | "\(.logical.w) \(.logical.h)"' 2> /dev/null | head -1)"
[[ ${#POINTER_SIZE[@]} == 2 ]] || POINTER_SIZE=(1280 720)

run env DBUS_SESSION_BUS_ADDRESS="$BUS" HOME="$HOME_DIR" XDG_CONFIG_HOME="$HOME_DIR/.config" \
  XDG_STATE_HOME="$HOME_DIR/.local/state" XDG_CACHE_HOME="$HOME_DIR/.cache" XDG_DATA_HOME="$HOME_DIR/.local/share" \
  ANDROMEDA_LOG_LEVEL=debug ANDROMEDA_PLAYER_MPV_OPTIONS="ao=null" ANDROMEDA_PLAYER_LYRICS_SITE="http://127.0.0.1:$PORT/api/" \
  "$PLAYER" > "$OUT/player.log" 2>&1 &
wait_for "the library is not listed" logged "library: 1 albums, 5 tracks"
action library.play-album "[<'Blossom'>]"
wait_for "the album does not play" title "Slow river"
run wtype -M ctrl -k l -m ctrl
wait_for "the .lrc beside the song is not shown" logged "lyrics: words, 4 lines"
mark
action seek "[<'20'>]"
wait_for "the sung line does not follow the song" logged "lyrics: at 2"
! logged "subtitles 1" || fail "the words also run as subtitles"
sleep 2
run grim "$OUT/1-words.png"
echo "PASS words beside the song, in time"

# The sung line stands at 42 % of the list, the next one 44 under it.
click -250 315
wait_for "a press on the next line does not go to its time" between 34 39
click -78 -98 # Off time?
click -84 -98 # Later
shifted() { [[ $(jq -r '."lyrics-shift" // {} | [.[]][0]' "$STATE" 2> /dev/null) == 0.2* ]]; }
wait_for "the change of the time is not kept" shifted
echo "PASS a line pressed, words moved"

[[ ! -s $ASKED ]] || fail "the site was asked for a song that has its words"
mark
player Player.Next
wait_for "a song without words does not ask" logged "lyrics: ask"
sleep 1.5
run grim "$OUT/2-ask.png"
[[ ! -s $ASKED ]] || fail "the site was asked before the person said so"
click -300 348 # Look Up This Song
wait_for "the words of the site are not shown" logged "lyrics: words, 2 lines"
jq -se 'length == 1 and .[0].path == "/api/get" and .[0].track_name == "Paper boats" and .[0].artist_name == "Mina Rai"
  and .[0].album_name == "Blossom" and .[0].duration == "90" and (.[0].agent | contains("Andromeda"))' "$ASKED" > /dev/null \
  || fail "the site was asked with: $(cat "$ASKED")"
sleep 1.5
run grim "$OUT/3-found.png"
mark
player Player.Next
wait_for "the next song does not ask" logged "lyrics: ask"
click -156 348 # Always Look Up
wait_for "a song the site does not have is not told" logged "lyrics: missing"
mark
player Player.Previous
wait_for "the words are not kept" logged "lyrics: words, 2 lines"
[[ $(grep -c 'Paper boats' "$ASKED") == 1 ]] || fail "the site was asked again for a song it answered"
echo "PASS looked up when told to, once"

kill "$SITE"; wait "$SITE" 2> /dev/null || true
mark
player Player.Next
wait_for "that the site has none is not kept" logged "lyrics: missing"
mark
player Player.Next
wait_for "no answer is not told" logged "lyrics: failed"
echo "PASS no answer"

# A .lrc file dropped on the window becomes the words of the song that plays.
printf '[00:02.00]Dropped in\n[00:40.00]And kept\n[01:00.00]For good\n' > "$HOME_DIR/words.lrc"
run env GDK_BACKEND=wayland DBUS_SESSION_BUS_ADDRESS="$BUS" python3 -I "$ROOT/tests/e2e/dnd_app.py" lyrics-source "$HOME_DIR/words.lrc" > "$OUT/source.log" 2>&1 &
source_window() { run "$ANDROMEDA" windows --json | jq -ce '[.. | objects | select(.title? == "lyrics-source")][0] // empty'; }
wait_for "the window to drag from did not open" source_window > /dev/null
sleep 1
s=$(source_window)
w=$(win)
fx=$(jq '.x + .w / 4 | floor' <<< "$s"); fy=$(jq '.y + .h / 2 | floor' <<< "$s")
tx=$(jq '[.x + 60, 40] | max' <<< "$w"); ty=$(jq '.y + .h - 120' <<< "$w") # its left end can be off the screen
mark
run "$ROOT/compositor/build-debug/tests/pointer-client" "${POINTER_SIZE[@]}" move "$fx" "$fy" pause 200 press 272 pause 100 \
  move $((fx - 30)) "$fy" pause 200 move $(((fx + tx) / 2)) $(((fy + ty) / 2)) pause 200 move "$tx" "$ty" pause 400 release 272 pause 300 > /dev/null
wait_for "a dropped .lrc file does not give the words" logged "lyrics: words, 3 lines"
mark
action seek "[<'0'>]" # past its first seconds, Previous goes to the start of the same song
sleep 0.5
player Player.Previous
wait_for "the song before did not come" logged "lyrics: missing"
mark
player Player.Next
wait_for "the dropped words are not kept" logged "lyrics: words, 3 lines"
echo "PASS a dropped .lrc file"
