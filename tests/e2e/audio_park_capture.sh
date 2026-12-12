#!/usr/bin/env bash
# Exercise the real capture pipeline and timeout, without touching any real audio server or device.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
source "$ROOT/tests/e2e/wait.sh"
D=$(mktemp -d)
export D
cleanup() {
  if [[ -n ${pid:-} ]]; then kill "$pid" 2>/dev/null || :; wait "$pid" || :; fi
  rm -rf "$D"
}
trap cleanup EXIT
cat > "$D/mock" <<'MOCK'
#!/usr/bin/env bash
set -eu
case ${0##*/} in
  sleep) echo "delay $1" >> "$D/log" ;; # log backoff rather than waiting
  pw-dump) [[ $1 != 11 ]] || echo '"target.object"' ;;
  pw-metadata)
    if [[ ${1:-} == -d && $3 == target.node ]]; then
      echo "follow $2" >> "$D/log"
      echo 1 > "$D/$2"
    fi ;;
  pactl)
    case $1 in
      subscribe) exec tail --pid="$PPID" -f /dev/null ;;
      list)
        case $3 in
          sinks)
            printf '1\tbluez_output.test\tx\tx\tRUNNING\n'
            [[ ! -e $D/park ]] || printf '2\tpark\tx\tx\tRUNNING\n' ;;
          sink-inputs)
            [[ ! -e $D/done ]] || exit 0
            for i in 11 12; do printf '%s\t%s\n' "$i" "$(<"$D/$i")"; done ;;
          modules) [[ ! -e $D/park ]] || printf '7\tmodule-null-sink\tsink_name=park\n' ;;
        esac ;;
      load-module) touch "$D/park" ;;
      unload-module) rm "$D/park"; [[ $(<"$D/n") != 10 ]] || touch "$D/done" ;;
      move-sink-input)
        echo "move $2 $3" >> "$D/log"
        if [[ $3 == park ]]; then echo 2; else echo 1; fi > "$D/$2" ;;
    esac ;;
  parec)
    n=$(($(<"$D/n") + 1)); echo "$n" > "$D/n"
    echo "probe $n $2" >> "$D/log"
    [[ " $* " == *" --channels=2 "* ]] || exit 1
    case $n in
      1|8) exit 1 ;;                     # recorder dies on entry or while parked
      2) exit 0 ;;                       # clean EOF but no samples
      3) head -c 8000 /dev/zero; exit 1 ;; # zeros followed by a recorder error
      4) ;;                              # no data before timeout
      5) head -c 7999 /dev/zero ;;       # incomplete stereo frame
      6) printf '\001\000\377\377' ;;    # opposite-phase stereo
      7|9) head -c 8000 /dev/zero ;;     # 250 ms of digital silence
      10) printf '\000\000\012\000' ;;   # right channel only
      *) exit 1 ;;
    esac
    exec /bin/sleep 10 ;;
esac
MOCK
chmod +x "$D/mock"
for cmd in sleep pactl parec pw-dump pw-metadata; do ln -s mock "$D/$cmd"; done
for i in 11 12; do echo 1 > "$D/$i"; done
echo 0 > "$D/n"
PATH="$D:$PATH" ANDROMEDA_PARK_SILENCE=0.25 bash "$ROOT/session/audio-park/andromeda-audio-park" 2>"$D/service" &
pid=$!
poll_for 8 test -e "$D/done" || { cat "$D/service" "$D/log"; exit 1; }
sleep 0.6
kill -0 "$pid"
diff -u - "$D/log" <<'EXPECTED'
probe 1 bluez_output.test.monitor
delay 1
probe 2 bluez_output.test.monitor
delay 2
probe 3 bluez_output.test.monitor
delay 4
probe 4 bluez_output.test.monitor
delay 5
probe 5 bluez_output.test.monitor
delay 5
probe 6 bluez_output.test.monitor
probe 7 bluez_output.test.monitor
move 11 park
move 12 park
probe 8 park.monitor
move 11 bluez_output.test
follow 12
delay 1
probe 9 bluez_output.test.monitor
move 11 park
move 12 park
probe 10 park.monitor
move 11 bluez_output.test
follow 12
EXPECTED
echo PASS
