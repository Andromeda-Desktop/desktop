#!/usr/bin/env bash
# Quick Share inside andromeda-linkd, driven over D-Bus org.andromeda.Link1.QuickShare, with a sender in a second network
# namespace. Proves: hidden by default (no mDNS service); setting Visible advertises it; an offer reaches D-Bus as the
# Offer signal with the sender, PIN, and files, and nothing is written before Accept; Accept saves the file in
# XDG_DOWNLOAD_DIR and emits Finished with its path; Decline reaches the sender as a rejection; visibility survives a
# daemon restart; Visible=false withdraws the service. Sending: StartDiscovery lists receivers in the other namespace
# (never the desktop itself), Send with a file descriptor delivers the file intact with SendPin and SendFinished "sent",
# a declining receiver ends as "declined", and StopDiscovery empties Nearby. Writes results.jsonl, signals.txt,
# linkd.log to $OUT (default ./artifacts/quickshare-daemon).
set -euo pipefail
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
source "$ROOT/tests/e2e/wait.sh"
OUT=${OUT:-$(pwd)/artifacts/quickshare-daemon}
BIN=${LINK_BIN:-$ROOT/link/target/debug}
[[ -x $BIN/andromeda-linkd ]] || { echo "SKIP: no Link build in $BIN"; exit 77; }
if [[ -z ${QS_IN_NS:-} ]]; then
  rm -rf "$OUT"
  mkdir -p "$OUT"
  exec env QS_IN_NS=1 OUT="$OUT" BIN="$BIN" unshare --user --map-root-user --net bash "$0"
fi

RUNTIME=$(mktemp -d /tmp/qsd-e2e.XXXX)
trap 'kill $(jobs -p) 2>/dev/null || true; wait 2>/dev/null; rm -rf "$RUNTIME"' EXIT
fail() { echo "FAIL: $*" >&2; exit 1; }
record() { printf '%s\n' "$1" >> "$OUT/results.jsonl"; }

ip link set lo up
ip link add d0 type veth peer name p0
unshare --net sleep infinity &
PHONE_NS=$!
phone_ns_ready() { [[ $(readlink /proc/$PHONE_NS/ns/net) != "$(readlink /proc/self/ns/net)" ]]; }
poll_for 1 phone_ns_ready || true
ip link set p0 netns "$PHONE_NS"
ip addr add 10.79.0.1/24 dev d0
ip link set d0 up
in_phone() { nsenter -t "$PHONE_NS" -n -- "$@"; }
# Only with "&": the program takes the place of the job's shell, so a kill of the job reaches it.
phone_job() { exec nsenter -t "$PHONE_NS" -n -- "$@"; }
in_phone ip link set lo up
in_phone ip addr add 10.79.0.2/24 dev p0
in_phone ip link set p0 up

dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --address="unix:path=$RUNTIME/bus" --nofork 2> "$OUT/dbus.log" &
poll_for 1 test -S "$RUNTIME/bus" || true
# The private bus stands in for the system bus too, so the BLE hint fails harmlessly instead of reaching BlueZ.
export DBUS_SESSION_BUS_ADDRESS=unix:path=$RUNTIME/bus DBUS_SYSTEM_BUS_ADDRESS=unix:path=$RUNTIME/bus
export HOME=$RUNTIME/home XDG_CONFIG_HOME=$RUNTIME/home/.config
mkdir -p "$XDG_CONFIG_HOME" "$RUNTIME/home/Incoming" "$RUNTIME/files" "$RUNTIME/phone-in"
echo 'XDG_DOWNLOAD_DIR="$HOME/Incoming"' > "$XDG_CONFIG_HOME/user-dirs.dirs"
DOWNLOADS=$RUNTIME/home/Incoming
head -c 5000000 /dev/urandom > "$RUNTIME/files/photo.jpg"
echo "decline me" > "$RUNTIME/files/nope.txt"

QS_IFACE=org.andromeda.Link1.QuickShare
prop() { gdbus call --session -d org.andromeda.Link1 -o /org/andromeda/Link1 -m org.freedesktop.DBus.Properties.Get "$QS_IFACE" "$1"; }
set_visible() {
  gdbus call --session -d org.andromeda.Link1 -o /org/andromeda/Link1 -m org.freedesktop.DBus.Properties.Set "$QS_IFACE" Visible "<$1>" > /dev/null
}
qs() { gdbus call --session -d org.andromeda.Link1 -o /org/andromeda/Link1 -m "$QS_IFACE.$1" "${@:2}" > /dev/null; }
start_linkd() {
  XDG_STATE_HOME=$RUNTIME/state "$BIN/andromeda-linkd" >> "$OUT/linkd.log" 2>&1 &
  LINKD=$!
  linkd_up() { prop Visible > /dev/null 2>&1; }
  WAIT_S=5 wait_for "andromeda-linkd did not come up" linkd_up
}
discover() { in_phone "$BIN/andromeda-quickshare" --name Phone discover --seconds 2; }
send() { phone_job "$BIN/andromeda-quickshare" --name "Test Phone" send "$@" 2>> "$OUT/send.log"; }
wait_signal() { poll_for 10 grep -q "$1" "$OUT/signals.txt" && return; fail "no $1 signal"; }

gdbus monitor --session -d org.andromeda.Link1 -o /org/andromeda/Link1 > "$OUT/signals.txt" 2>&1 &
start_linkd
[[ $(prop Visible) == "(<false>,)" ]] || fail "visible by default: $(prop Visible)"
[[ -z $(discover) ]] || fail "a hidden desktop advertises"
record '{"step":"hidden-by-default"}'

set_visible true
NAME=$(prop Name | sed -E "s/^\(<'(.*)'>,\)$/\1/")
for _ in $(seq 5); do discover | grep -q "\"name\":\"$NAME\"" && break; done
discover | grep -q "\"name\":\"$NAME\"" || fail "visible but not on mDNS as $NAME"
record "{\"step\":\"visible-on-mdns\",\"name\":\"$NAME\"}"

send --to "$NAME" "$RUNTIME/files/photo.jpg" > "$RUNTIME/send1.jsonl" &
SENDER=$!
wait_signal "QuickShare.Offer"
OFFER=$(grep "QuickShare.Offer" "$OUT/signals.txt" | tail -1)
ID=$(echo "$OFFER" | sed -E 's/.*Offer \(uint64 ([0-9]+),.*/\1/')
echo "$OFFER" | grep -q "'Test Phone'" && echo "$OFFER" | grep -q "('photo.jpg', int64 5000000)" || fail "offer lacks sender or file: $OFFER"
[[ -z $(ls -A "$DOWNLOADS") ]] || fail "bytes written before Accept: $(ls -A "$DOWNLOADS")"
qs Accept "$ID"
wait "$SENDER" || fail "the sender failed after Accept"
wait_signal "Finished (uint64 $ID, 'received'"
cmp -s "$RUNTIME/files/photo.jpg" "$DOWNLOADS/photo.jpg" || fail "saved file differs"
PIN=$(sed -n 's/.*"pin":"\([0-9]*\)".*/\1/p' "$RUNTIME/send1.jsonl")
echo "$OFFER" | grep -q "'$PIN'" || fail "PIN on D-Bus differs from the sender's $PIN"
record "{\"step\":\"accept-saves\",\"id\":$ID,\"pin\":\"$PIN\"}"

send --addr 10.79.0.1:4718 "$RUNTIME/files/nope.txt" > "$RUNTIME/send2.jsonl" &
SENDER=$!
two_offers() { [[ $(grep -c "QuickShare.Offer" "$OUT/signals.txt") -ge 2 ]]; }
poll_for 10 two_offers || true
ID=$(grep "QuickShare.Offer" "$OUT/signals.txt" | tail -1 | sed -E 's/.*Offer \(uint64 ([0-9]+),.*/\1/')
qs Decline "$ID"
wait "$SENDER" || true
grep -q '"rejected":2' "$RUNTIME/send2.jsonl" || fail "decline not reported to the sender: $(cat "$RUNTIME/send2.jsonl")"
[[ ! -e $DOWNLOADS/nope.txt ]] || fail "a declined file was saved"
wait_signal "Finished (uint64 $ID, 'declined'"
record "{\"step\":\"decline\",\"id\":$ID}"

phone_job "$BIN/andromeda-quickshare" --name "Phone Receiver" receive --dir "$RUNTIME/phone-in" --port 47300 --consent accept \
  > "$RUNTIME/phone-recv.jsonl" 2>> "$OUT/phone-recv.log" &
phone_job "$BIN/andromeda-quickshare" --name "Picky Phone" receive --dir "$RUNTIME/phone-in" --port 47301 --consent decline \
  > "$RUNTIME/phone-decline.jsonl" 2>> "$OUT/phone-recv.log" &
# linkd ends discovery when its caller leaves the bus, so one connection that stays calls Start and Stop.
mkfifo "$RUNTIME/discovery.in"
exec 4<> "$RUNTIME/discovery.in"
python3 -I -c '
import sys
from gi.repository import Gio
bus = Gio.bus_get_sync(Gio.BusType.SESSION)
call = lambda m: bus.call_sync("org.andromeda.Link1", "/org/andromeda/Link1", sys.argv[1], m, None, None, 0, -1, None)
call("StartDiscovery")
for line in sys.stdin:
    if line.strip() == "stop":
        call("StopDiscovery")
' "$QS_IFACE" <&4 &
nearby_id() { prop Nearby | { grep -o "('[^']*', '$1')" || true; } | cut -d"'" -f2; }
receivers_nearby() { [[ -n $(nearby_id "Phone Receiver") && -n $(nearby_id "Picky Phone") ]]; }
poll_for 10 receivers_nearby || true
PEER=$(nearby_id "Phone Receiver")
[[ -n $PEER ]] || fail "discovery did not find the receiver: $(prop Nearby)"
[[ -z $(nearby_id "$NAME") ]] || fail "the desktop lists itself as nearby"
bus_call() { busctl --address="$DBUS_SESSION_BUS_ADDRESS" call org.andromeda.Link1 /org/andromeda/Link1 "$QS_IFACE" "$@"; }
SEND=$(bus_call Send "sa(hs)" "$PEER" 1 3 photo.jpg 3< "$RUNTIME/files/photo.jpg" | awk '{print $2}')
wait_signal "SendFinished (uint64 $SEND, 'sent'"
grep -q "SendPin (uint64 $SEND, 'Phone Receiver'" "$OUT/signals.txt" || fail "no SendPin for send $SEND"
cmp -s "$RUNTIME/files/photo.jpg" "$RUNTIME/phone-in/photo.jpg" || fail "the phone did not get the file intact"
record "{\"step\":\"send-to-nearby\",\"id\":$SEND}"
SEND=$(bus_call Send "sa(hs)" "$(nearby_id "Picky Phone")" 1 3 nope.txt 3< "$RUNTIME/files/nope.txt" | awk '{print $2}')
wait_signal "SendFinished (uint64 $SEND, 'declined'"
record "{\"step\":\"send-declined\",\"id\":$SEND}"
echo stop >&4
nearby_cleared() { [[ $(prop Nearby) == "(<@a(ss) []>,)" ]]; }
poll_for 5 nearby_cleared || true
[[ $(prop Nearby) == "(<@a(ss) []>,)" ]] || fail "Nearby not cleared on StopDiscovery: $(prop Nearby)"

kill "$LINKD"; wait "$LINKD" || true
start_linkd
[[ $(prop Visible) == "(<true>,)" ]] || fail "visibility lost across a restart"
set_visible false
sleep 1 # real time: the mDNS goodbye
[[ -z $(discover | grep "\"name\":\"$NAME\"") ]] || fail "still advertised after Visible=false"
record '{"step":"persists-and-hides"}'
cat "$OUT/results.jsonl"
echo "PASS; artifacts: $OUT"
