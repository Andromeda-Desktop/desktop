#!/usr/bin/env bash
# Switch user in greetd (patch 0011), with real PAM, logind and virtual terminals and stand-in compositors.
# Runs as root in a throwaway system with systemd and its own VTs: it stops greetd, and logs two test people in and out.
# Not in CI, which has no VTs. A container on a machine without a desktop works:
#   debootstrap --include=systemd,dbus,libpam-systemd,python3-dbus,python3-gi,kbd noble /root/duo
#   (inside: users asha (password a), pankaj (p) and greeter)
#   systemd-nspawn -b -D /root/duo --capability=all --private-network $(printf -- "--bind=/dev/tty%s " {0..12}) \
#     --property=DeviceAllow="char-tty rwm"
# Usage: several_people.sh GREETD_BINARY [GROUP]. The group "service" also needs andromeda-system running.
set -u
GREETD=$1; HERE=$(cd "$(dirname "$0")" && pwd); T=/run/su-test; fails=0
SOCK=/run/greetd-handoff/control.sock
A=$(id -u asha); P=$(id -u pankaj)
fresh() { # [mode-greeter]
  systemctl stop su-greetd 2>/dev/null; systemctl reset-failed su-greetd 2>/dev/null
  pkill -KILL -f fake_session.py; loginctl kill-user asha pankaj greeter 2>/dev/null; sleep .5
  # A failed run can leave the VT on screen in graphics mode without a session, where the kernel ignores every switch.
  python3 -c 'import fcntl; fcntl.ioctl(open("/dev/tty0", "w"), 0x4B3A, 0)'; chvt 1
  rm -rf $T; mkdir -m 0777 $T
  cat > $T/greetd.toml <<C
[terminal]
vt = 1
graphics = true
handoff = true
[general]
service = "login"
[default_session]
command = "python3 $HERE/fake_session.py greeter"
user = "greeter"
service = "su-greeter"
C
  printf 'auth required pam_permit.so\naccount required pam_permit.so\nsession required pam_systemd.so\n' > /etc/pam.d/su-greeter
  systemctl stop getty@tty1 2>/dev/null
  systemd-run -q --unit=su-greetd -p KillMode=control-group -p StandardOutput=append:$T/greetd.log -p StandardError=append:$T/greetd.log "$GREETD" --config $T/greetd.toml
  greeter
}
ask() { python3 - "$SOCK" "$*" <<'Y'
import socket,sys
s=socket.socket(socket.AF_UNIX); s.connect(sys.argv[1]); s.sendall(sys.argv[2].encode()+b"\n"); print(s.makefile().readline().strip())
Y
}
tell() { local u=$1; shift; echo "$*" > $T/.$u; chmod 666 $T/.$u; mv $T/.$u $T/$u.cmd; }
screen() { # who has the VT on screen
  local vt s; vt=$(tr -dc 0-9 < /sys/class/tty/tty0/active)
  for s in $(loginctl list-sessions --no-legend | awk '{print $1}'); do
    [[ $(loginctl show-session "$s" -p VTNr -p Active -p State --value 2>/dev/null | paste -sd' ') == "$vt yes active" ]] && loginctl show-session "$s" -p Name --value; done | paste -sd+; }
in_() { loginctl list-sessions --no-legend | awk '$3=="asha"||$3=="pankaj"{print $3}' | sort | paste -sd+; }
is() { # description, wanted screen, wanted people: waits up to $W (12) s
  local i got; for ((i = 0; i < ${W:-12} * 5; i++)); do got="$(screen)|$(in_)"; [[ $got == "$2|$3" ]] && { echo "ok    $1"; return; }; sleep .2; done
  echo "FAIL  $1: wanted $2|$3, got $got"; fails=$((fails + 1)); }
eq() { [[ $2 == "$3" ]] && echo "ok    $1" || { echo "FAIL  $1: wanted '$3', got '$2'"; fails=$((fails + 1)); }; }
stays() { # description, screen, people: nothing may change for $W (3) s
  local i; for ((i = 0; i < ${W:-3} * 5; i++)); do [[ "$(screen)|$(in_)" == "$2|$3" ]] || { echo "FAIL  $1: got $(screen)|$(in_)"; fails=$((fails + 1)); return; }; sleep .2; done; echo "ok    $1"; }
on_screen() { local i n=$(grep -c "on screen" $T/$1.log 2>/dev/null); for ((i = 0; i < 60; i++)); do [[ $(tail -n1 $T/$1.log 2>/dev/null) == *"on screen"* ]] && return; sleep .1; done; }
greeter() { on_screen greeter; }
said() { # description, user, text: a line of the user's log since their last command starts so, within 6 s
  local i; for ((i = 0; i < 30; i++)); do tac $T/$2.log | sed '/\] command/q' | grep -q "\] $3" && { echo "ok    $1"; return; }; sleep .2; done
  echo "FAIL  $1: $2 never said '$3'"; fails=$((fails + 1)); }
open_ones() { # people whose session is not locked
  local s; for s in $(loginctl list-sessions --no-legend | awk '$3=="asha"||$3=="pankaj"{print $1}'); do
    [[ $(loginctl show-session "$s" -p LockedHint --value) == no ]] && loginctl show-session "$s" -p Name --value; done | sort | paste -sd+; }
login() { on_screen greeter; tell greeter login "$1" "$2"; }
both() { login pankaj p; W=12 is "  (pankaj logs in)" pankaj pankaj; on_screen pankaj; sleep .5; ask greeter >/dev/null; W=12 is "  (login screen beside)" greeter pankaj; sleep .5; login asha a; W=12 is "  (asha logs in)" asha asha+pankaj; on_screen asha; sleep 1; }

case ${2:-all} in all) for t in one alone switch same logout behind greeter_dies silent half crash early stop service; do "$0" "$1" $t; fails=$((fails + $?)); done; echo "$fails failed"; exit $fails ;; esac
echo "== $2"; fresh
case $2 in
one)
  is "the login screen comes up" greeter ""
  login pankaj p; is "one person logs in" pankaj pankaj; on_screen pankaj; sleep 1
  tell pankaj logout; is "and out, to the login screen" greeter ""; sleep 1
  login asha a; is "the next person logs in" asha asha; on_screen asha; sleep 1
  tell asha exit; is "a session that just ends leads to the login screen" greeter "" ;;
alone)
  echo early > $T/mode-session; tell greeter start asha a; sleep 1
  is "a desktop that ends while it starts, with nobody else in" greeter ""
  rm $T/mode-session; login asha a; is "asha logs in" asha asha ;;
switch)
  eq "nobody but root may ask" "$(stat -c '%U %a' $SOCK)" "root 600"
  eq "an unknown request" "$(ask hello)" "error unknown request"
  eq "someone who is not in" "$(ask person $A)" "error this person is not logged in"
  both; eq "one login screen at a time" "$(pgrep -u greeter -fc 'python3.*greeter$')" 0
  s=$(date +%s%N); eq "back to pankaj" "$(ask person $P)" ok; echo "      $((($(date +%s%N) - s) / 1000000)) ms"
  is "pankaj is on screen, asha stays in" pankaj asha+pankaj
  ask person $A >/dev/null; is "asha again" asha asha+pankaj
  ask greeter >/dev/null; is "a login screen beside both" greeter asha+pankaj; greeter; sleep .5
  eq "from the login screen to pankaj" "$(ask person $P)" ok; is "pankaj is on screen" pankaj asha+pankaj; sleep 1
  eq "that login screen has ended" "$(pgrep -u greeter -fc 'python3.*greeter$')" 0
  ask greeter >/dev/null; ask greeter >/dev/null; is "asked twice, one login screen" greeter asha+pankaj; greeter
  eq "just one" "$(pgrep -u greeter -fc 'python3.*greeter$')" 1 ;;
same)
  both; ask greeter >/dev/null; is "the login screen" greeter asha+pankaj; pid=$(pgrep -u pankaj -fo fake_session); login pankaj p
  is "logging in again leads to the running session" pankaj asha+pankaj
  eq "it is the same session" "$(pgrep -u pankaj -f fake_session | paste -sd' ')" "$pid" ;;
logout)
  both; tell asha logout; is "asha logs out, pankaj stays in" greeter pankaj; greeter; sleep .5
  ask person $P >/dev/null; is "pankaj is back" pankaj pankaj; sleep 1
  tell pankaj logout; is "the last one logs out" greeter "" ;;
behind)
  both; tell pankaj exit; is "pankaj's session ends in the background" asha asha; stays "asha keeps the screen" asha asha
  ask greeter >/dev/null; is "a login screen again" greeter asha; greeter; sleep .5; login pankaj p; is "pankaj logs in again" pankaj asha+pankaj; on_screen pankaj; sleep 1
  loginctl activate $(loginctl list-sessions --no-legend | awk '$3=="asha"{print $1}'); is "logind switches without greetd" asha asha+pankaj
  tell pankaj exit; is "the last one to log in ends in the background" asha asha; W=4 stays "asha keeps the screen" asha asha
  tell asha logout; is "asha logs out" greeter "" ;;
greeter_dies)
  both; echo dies > $T/mode-greeter; eq "asked for a login screen that crashes" "$(ask greeter)" ok; W=5 stays "asha keeps the screen" asha asha+pankaj
  tell asha exit; W=20 is "asha ends, the login screen crashes three times: pankaj comes back" pankaj pankaj
  eq "greetd goes on" "$(systemctl is-active su-greetd)" active
  rm $T/mode-greeter; sleep 1; ask greeter >/dev/null; is "a login screen that works again" greeter pankaj ;;
silent)
  both; echo silent > $T/mode-greeter; ask greeter >/dev/null; W=30 stays "a login screen that hangs is ended, asha keeps the screen" asha asha+pankaj
  eq "it is gone" "$(pgrep -u greeter -fc 'python3.*greeter$')" 0; rm $T/mode-greeter
  ask greeter >/dev/null; is "the next one works" greeter asha+pankaj ;;
half)
  both; ask greeter >/dev/null; is "the login screen" greeter asha+pankaj; greeter; tell greeter half asha; sleep 1
  ask person $P >/dev/null; is "to pankaj in the middle of a password" pankaj asha+pankaj; sleep 1
  tell asha exit; sleep 2; ask greeter >/dev/null; is "a login screen" greeter pankaj; login asha a; is "it can log in" asha asha+pankaj ;;
crash)
  both; pkill -KILL -u asha -f fake_session; is "the session on screen is killed: login screen, pankaj stays in" greeter pankaj; greeter; sleep .5
  ask person $P >/dev/null; is "pankaj is back" pankaj pankaj; sleep 1
  ask greeter >/dev/null; is "the login screen" greeter pankaj; greeter; pkill -KILL -u greeter -f fake_session; sleep 1.5; is "the login screen is killed and comes back" greeter pankaj ;;
early)
  login pankaj p; is "pankaj logs in" pankaj pankaj; on_screen pankaj; sleep .5; ask greeter >/dev/null; is "a login screen" greeter pankaj; greeter; sleep .5
  echo early > $T/mode-session; tell greeter start asha a; sleep 1
  is "a desktop that ends while it starts leads to the login screen, pankaj stays in" greeter pankaj
  greeter; sleep .5; ask person $P >/dev/null; is "pankaj is back" pankaj pankaj ;;
service)
  login pankaj p; is "pankaj logs in" pankaj pankaj; on_screen pankaj; sleep .5
  tell pankaj switch; is "pankaj asks for a login screen" greeter pankaj; said "the service says so" pankaj 'switched s "login"'; eq "pankaj's session is locked" "$(open_ones)" ""
  login asha a; is "asha logs in" asha asha+pankaj; on_screen asha; sleep .5; eq "only asha's is open" "$(open_ones)" asha
  tell asha switch pankaj; is "asha switches to pankaj" pankaj asha+pankaj; eq "both are locked" "$(open_ones)" ""
  tell pankaj unlock; sleep .5; eq "pankaj unlocks" "$(open_ones)" pankaj
  tell asha switch asha; said "asha cannot switch from the background" asha "not switched: Call failed: Access denied"; stays "pankaj keeps the screen" pankaj asha+pankaj
  loginctl activate $(loginctl list-sessions --no-legend | awk '$3=="asha"{print $1}'); is "a switch without the service" asha asha+pankaj; sleep 1; eq "pankaj's session locks anyway" "$(open_ones)" ""
  tell asha switch; is "a login screen" greeter asha+pankaj; greeter; sleep .5
  tell greeter switch asha; is "from the login screen to asha" asha asha+pankaj
  echo nolock > $T/mode-session; tell asha exit; is "asha ends" greeter pankaj; login asha a; is "asha is back, with a lock that fails" asha asha+pankaj; on_screen asha; sleep .5
  tell asha switch pankaj; W=7 stays "a session that cannot lock keeps the screen" asha asha+pankaj; said "and says why" asha "not switched: Call failed: the session of asha did not lock" ;;
stop)
  both; systemctl stop su-greetd; sleep 2; eq "a stop ends everyone" "$(in_)" ""; eq "cleanly" "$(systemctl is-failed su-greetd)" inactive ;;
esac
systemctl stop su-greetd; [[ $fails == 0 ]] || { echo "--- greetd"; tail -20 $T/greetd.log; tail -n 25 $T/*.log | grep -v ^$ | tail -60; }
exit $fails
