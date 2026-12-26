#!/usr/bin/env bash
# system/data/andromeda-memory against a made-up /proc and /sys: which computers get which kind of compressed swap, that
# swap of the user or the system stays, and that stop takes everything back.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
SCRIPT=$ROOT/system/data/andromeda-memory
OUT=$(mktemp -d /tmp/memory-service.XXXXXX)
trap 'rm -rf "$OUT"' EXIT
fail() { echo "FAIL: $CASE: $*" >&2; exit 1; }

# computer NAME: 4 GB, no swap, zswap off, every algorithm; each case changes what it is about.
computer() {
  CASE=$1; R=$OUT/$1; export ANDROMEDA_MEMORY_ROOT=$R
  mkdir -p "$R"/{bin,run,var/lib,etc/systemd/system,proc/sys/vm,sys/class/zram-control,sys/block/zram0,sys/module/zswap/parameters,sys/kernel/mm/lru_gen}
  printf 'MemTotal:        4003464 kB\nMemAvailable:    3000000 kB\n' >"$R/proc/meminfo"
  printf 'Filename\tType\tSize\tUsed\tPriority\n' >"$R/proc/swaps"
  echo "root=/dev/sda1 quiet" >"$R/proc/cmdline"
  echo 60 >"$R/proc/sys/vm/swappiness"; echo 3 >"$R/proc/sys/vm/page-cluster"
  echo 0 >"$R/sys/class/zram-control/hot_add"; : >"$R/sys/class/zram-control/hot_remove"
  echo "[lzo-rle] lzo lz4 lz4hc zstd deflate" >"$R/sys/block/zram0/comp_algorithm"
  echo 0 >"$R/sys/kernel/mm/lru_gen/min_ttl_ms"
  : >"$R/sys/block/zram0/disksize"; : >"$R/sys/block/zram0/reset"
  z=$R/sys/module/zswap/parameters; echo N >"$z/enabled"; echo lzo >"$z/compressor"; echo N >"$z/shrinker_enabled"
  printf '#!/bin/sh\nexit 0\n' >"$R/bin/mkswap"
  # shellcheck disable=SC2016
  printf '#!/bin/sh\necho "$3 partition 4003460 ${SWAP_USED:-0} $2" >>"%s/proc/swaps"\n' "$R" >"$R/bin/swapon"
  # shellcheck disable=SC2016
  printf '#!/bin/sh\necho swapoff "$1" >>"%s/calls"\nsed -i "\\#^$1 #d" "%s/proc/swaps"\n' "$R" "$R" >"$R/bin/swapoff"
  chmod +x "$R"/bin/*
}
disk_swap() { echo "/swap.img file 4194300 0 -2" >>"$R/proc/swaps"; }
snapshot() { (cd "$R" && grep -r . proc sys/module sys/block/zram0/comp_algorithm | sort); }
is() { [[ $(cat "$R/$1") == "$2" ]] || fail "$1 is '$(cat "$R/$1")', wanted '$2'"; }
status() { [[ $("$SCRIPT" status | head -n 1) == "$1" ]] || fail "status: $("$SCRIPT" status), wanted $1"; }
untouched() { [[ $(snapshot) == "$BEFORE" ]] || fail "it changed something: $(diff <(echo "$BEFORE") <(snapshot))"; }

computer no-swap
BEFORE=$(snapshot)
"$SCRIPT" start >"$OUT/log"
grep -q "^/dev/zram0 partition .* 100$" "$R/proc/swaps" || fail "no swap: $(cat "$R/proc/swaps" "$OUT/log")"
is sys/block/zram0/disksize 8006928K
is sys/block/zram0/comp_algorithm zstd
is proc/sys/vm/page-cluster 0
is sys/module/zswap/parameters/enabled N
is sys/kernel/mm/lru_gen/min_ttl_ms 1000
status kind=zram
[[ ! -e $R/var/lib/andromeda-memory/trying ]] || fail "the marker stayed"
[[ $("$SCRIPT" start) == "already set up" ]] || fail "a second start did something"
"$SCRIPT" stop
echo "[lzo-rle] lzo lz4 lz4hc zstd deflate" >"$R/sys/block/zram0/comp_algorithm" # what a reset does
untouched
is sys/class/zram-control/hot_remove 0
is sys/block/zram0/reset 1
is sys/kernel/mm/lru_gen/min_ttl_ms 0
status kind=none

computer an-old-kernel-without-zstd
echo "lzo [lzo-rle] lz4" >"$R/sys/block/zram0/comp_algorithm"
"$SCRIPT" start >"$OUT/log"
is sys/block/zram0/comp_algorithm lz4

# Arch builds zswap in and on: in front of zram it would compress twice.
computer zswap-on-by-default
echo Y >"$R/sys/module/zswap/parameters/enabled"
"$SCRIPT" start >"$OUT/log"
is sys/module/zswap/parameters/enabled N
"$SCRIPT" stop
is sys/module/zswap/parameters/enabled Y

computer a-disk-swap
disk_swap
BEFORE=$(snapshot)
"$SCRIPT" start >"$OUT/log"
is sys/module/zswap/parameters/enabled Y
is sys/module/zswap/parameters/compressor zstd
status kind=zswap
grep -q zram "$R/proc/swaps" && fail "a second swap beside the user's"
"$SCRIPT" stop
untouched

computer a-disk-swap-with-zswap-on
disk_swap; echo Y >"$R/sys/module/zswap/parameters/enabled"
BEFORE=$(snapshot)
"$SCRIPT" start >"$OUT/log"
untouched
status kind=own

computer a-command-line-that-decides
disk_swap; echo "root=/dev/sda1 zswap.enabled=0" >"$R/proc/cmdline"
BEFORE=$(snapshot)
"$SCRIPT" start >"$OUT/log"
untouched

computer zram-of-the-system
echo "/dev/zram0 partition 4003460 0 100" >>"$R/proc/swaps"
BEFORE=$(snapshot)
"$SCRIPT" start >"$OUT/log"
untouched
is sys/kernel/mm/lru_gen/min_ttl_ms 1000
status kind=own
"$SCRIPT" stop
untouched
is sys/kernel/mm/lru_gen/min_ttl_ms 0

computer zram-generator-switched-off
: >"$R/etc/systemd/zram-generator.conf"
BEFORE=$(snapshot)
"$SCRIPT" start >"$OUT/log"
untouched
status kind=none

computer kubelet
mkdir -p "$R/etc/systemd/system/multi-user.target.wants"; : >"$R/etc/systemd/system/multi-user.target.wants/kubelet.service"
BEFORE=$(snapshot)
"$SCRIPT" start >"$OUT/log"
untouched

computer swap-masked
ln -s /dev/null "$R/etc/systemd/system/swap.target"
BEFORE=$(snapshot)
"$SCRIPT" start >"$OUT/log"
untouched

computer a-large-one
printf 'MemTotal:       32654321 kB\nMemAvailable:   30000000 kB\n' >"$R/proc/meminfo"
"$SCRIPT" start >"$OUT/log"
is sys/block/zram0/disksize 8388608K

computer values-of-the-user
echo 10 >"$R/proc/sys/vm/swappiness"; echo 200 >"$R/sys/kernel/mm/lru_gen/min_ttl_ms"
"$SCRIPT" start >"$OUT/log"
is proc/sys/vm/swappiness 10
is sys/kernel/mm/lru_gen/min_ttl_ms 200
"$SCRIPT" stop
is proc/sys/vm/swappiness 10
is sys/kernel/mm/lru_gen/min_ttl_ms 200

computer a-value-changed-since
"$SCRIPT" start >"$OUT/log"
echo 1 >"$R/proc/sys/vm/page-cluster"
"$SCRIPT" stop
is proc/sys/vm/page-cluster 1

computer no-zram
rm -r "$R/sys/class/zram-control"; printf '#!/bin/sh\nexit 1\n' >"$R/bin/modprobe"; chmod +x "$R/bin/modprobe"
BEFORE=$(snapshot)
"$SCRIPT" start >"$OUT/log" || fail "a failed service alerts the user"
untouched
status kind=none

computer mkswap-fails
printf '#!/bin/sh\nexit 1\n' >"$R/bin/mkswap"
"$SCRIPT" start >"$OUT/log"
is sys/class/zram-control/hot_remove 0
is proc/sys/vm/page-cluster 3
status kind=none

# The computer stopped inside the setup: this kernel is left alone, the next one gets it.
computer stopped-inside
mkdir -p "$R/var/lib/andromeda-memory"; uname -r >"$R/var/lib/andromeda-memory/trying"
BEFORE=$(snapshot)
"$SCRIPT" start >"$OUT/log"
untouched
echo 1.2.3 >"$R/var/lib/andromeda-memory/trying"
"$SCRIPT" start >"$OUT/log"
status kind=zram

# Too full to take its pages back: it stays until the restart.
computer full
SWAP_USED=2900000 "$SCRIPT" start >"$OUT/log"
[[ $("$SCRIPT" stop) == *"next restart" ]] || fail "it switched a full swap off"
[[ ! -e $R/calls ]] || fail "$(cat "$R/calls")"
echo PASS
