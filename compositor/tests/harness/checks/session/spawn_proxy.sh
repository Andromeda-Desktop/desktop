#!/usr/bin/env bash
# What the compositor starts (the path of key bindings, autostart and `msg spawn:`) gets the relay's address from
# $XDG_RUNTIME_DIR/andromeda-proxy/address, read at each start: nothing without the file, and another program's proxy in
# the compositor's environment is left alone. Runs private instances, whose environment this check chooses.
set -euo pipefail
source "$ANDROMEDA_REPO/../tests/headless.sh"

readonly RELAY=http://127.0.0.1:4000
WORK=$(mktemp -d /tmp/umx.XXXXXXXX)
SERVER_PID=

stop() {
  [[ -n $SERVER_PID ]] && kill -KILL "$SERVER_PID" 2> /dev/null || true
  [[ -n $SERVER_PID ]] && wait "$SERVER_PID" 2> /dev/null || true
  SERVER_PID=
}
trap 'stop; rm -rf "$WORK"' EXIT

cat > "$WORK/report" << 'EOF'
printf '%s|%s|%s|%s' "$http_proxy" "$HTTPS_PROXY" "$all_proxy" "$no_proxy" > "$1.part" && mv "$1.part" "$1"
EOF
printf '[general]\nxwayland = false\nautostart = []\n' > "$WORK/config.toml"

# start NAME [VAR=VALUE...]: an instance in $WORK/NAME that has no proxy variables but the ones given.
start() {
  RUNTIME=$WORK/$1
  shift
  mkdir -p "$RUNTIME/andromeda-proxy"
  headless_compositor "$RUNTIME" 1 "$WORK/config.toml" -uDBUS_SESSION_BUS_ADDRESS -uhttp_proxy -uHTTP_PROXY \
    -uhttps_proxy -uHTTPS_PROXY -uall_proxy -uALL_PROXY -uno_proxy -uNO_PROXY "$@" > "$RUNTIME/compositor.log" 2>&1 &
  SERVER_PID=$!
  wait_compositor "$SERVER_PID" "$RUNTIME/andromeda-wayland-0.sock" || { sed 's/^/  | /' "$RUNTIME/compositor.log"; exit 1; }
}

# expect WANT WHAT: what a program started now has.
expect() {
  local out=$RUNTIME/got
  rm -f "$out"
  ANDROMEDA_SOCKET=$RUNTIME/andromeda-wayland-0.sock "$ANDROMEDA" msg "spawn:sh $WORK/report $out" > /dev/null
  for _ in $(seq 200); do
    [[ -e $out ]] && break
    sleep 0.05
  done
  [[ -e $out && $(< "$out") == "$1" ]] && return 0
  echo "$2: got '$(cat "$out" 2> /dev/null)', want '$1'"
  exit 1
}

start plain
expect '|||' "without the file"
echo "$RELAY" > "$RUNTIME/andromeda-proxy/address"
expect "$RELAY|$RELAY|$RELAY|localhost,127.0.0.1,::1" "with the file"
echo "http://other:1" > "$RUNTIME/andromeda-proxy/address"
expect '|||' "with a file that does not name the relay"
stop

start foreign http_proxy=http://other:1
echo "$RELAY" > "$RUNTIME/andromeda-proxy/address"
expect 'http://other:1|||' "with another program's proxy"
stop

start direct no_proxy=intranet
echo "$RELAY" > "$RUNTIME/andromeda-proxy/address"
expect "$RELAY|$RELAY|$RELAY|intranet" "with the user's own direct hosts"

echo "started programs get the relay from its file, and another proxy is left alone"
