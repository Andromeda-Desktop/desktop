#!/bin/bash
# Soak sampler, runs on the laptop as root: the compositor has cap_sys_nice, so a user cannot read its /proc files.
# Usage: sample.sh <out-dir> [interval-s]

# DRM fdinfo: client IDs can be device-local; several fds can share a client.
# Empty TSV fields mean unavailable, independently for total and resident KiB.
gpu() {
  { grep -sH '^drm-' "$1"/* || :; } | awk -F: '
    {
      f = $1
      value = substr($0, length(f) + length($2) + 3)
      gsub(/^[ \t]+|[ \t]+$/, "", value)
      files[f] = 1
    }
    $2 == "drm-pdev" { dev[f] = value; next }
    $2 == "drm-client-id" && value ~ /^[0-9]+$/ { id[f] = value; next }
    $2 ~ /^drm-total-cycles-/ { next }
    $2 ~ /^drm-(total|resident|memory)-./ {
      split(value, v, /[ \t]+/)
      if (value !~ /^[0-9]+([ \t]+(B|KiB|MiB|GiB))?$/) {
        invalid[$2 ~ /^drm-total-/ ? 1 : 2] = 1
        next
      }
      scale = v[2] == "KiB" ? 1 : v[2] == "MiB" ? 1024 : v[2] == "GiB" ? 1048576 : 1/1024
      # AMD drm-memory-* is a deprecated alias of drm-resident-*, not total.
      field = $2
      sub(/^drm-memory-/, "drm-resident-", field)
      amount[f,field] = v[1] * scale
    }
    END {
      for (f in files) {
        if (!(f in id)) { printf "\t"; exit }
        client[f] = dev[f] SUBSEP id[f]
        clients[client[f]] = 1
      }
      for (i in amount) {
        split(i, parts, SUBSEP)
        c = client[parts[1]]
        field = parts[2]
        if (seen[c,field]++) continue
        kind = field ~ /^drm-total-/ ? 1 : 2
        have[c,kind] = 1
        sum[kind] += amount[i]
      }
      for (k = 1; k <= 2; k++) {
        if (k == 2) printf "\t"
        complete = (k in sum) && !(k in invalid)
        for (c in clients) if (!((c,k) in have)) complete = 0
        if (complete) printf "%d", sum[k]
      }
    }'
}

# Allow synthetic fdinfo fixtures without starting the live sampler.
[[ ${BASH_SOURCE[0]:-$0} == "$0" ]] || return 0
set -u
out=${1:?out dir}
interval=${2:-30}
mkdir -p "$out"
tsv=$out/samples.tsv
tick=$(getconf CLK_TCK)
re='^(andromeda|noctalia|xdg-desktop-por|avahi-daemon|Xwayland|xwayland-sat|pipewire|wireplumber)'
declare -A pcpu pwk pname known

[[ -s $tsv ]] || printf 't\tkind\tpid\tname\tcpu_ms\twakeups\tthreads\tfds\tpss_kb\tpdirty_kb\tanon_kb\tgpu_kb\tgpu_res_kb\tpower_w\tload1\tmemavail_kb\tswap_kb\ttemp_c\tnote\n' >"$tsv"

procname() {
  local -a argv
  mapfile -d '' -t argv 2>/dev/null <"/proc/$1/cmdline" || return 1
  ((${#argv[@]})) || return 1
  local n=${argv[0]##*/}
  [[ $n == bash || $n == sh ]] && n=${argv[1]##*/}
  [[ ${argv[1]:-} == lock || ${argv[1]:-} == --session ]] && n+=-${argv[1]#--}
  printf %s "$n"
}

machine() {
  local now=$1 pw= st t= m
  if [[ -r /sys/class/power_supply/BAT0/power_now ]]; then
    st=$(</sys/class/power_supply/BAT0/status)
    [[ $st == Discharging ]] && pw=$(awk '{printf "%.2f", $1 / 1e6}' /sys/class/power_supply/BAT0/power_now)
  fi
  for z in /sys/class/thermal/thermal_zone*; do
    [[ $(<"$z/type") == x86_pkg_temp ]] && t=$(($(<"$z/temp") / 1000))
  done
  m=$(awk '/^MemAvailable/{a=$2} /^SwapTotal/{s=$2} /^SwapFree/{f=$2} END{printf "%d\t%d", a, s-f}' /proc/meminfo)
  printf '%s\tmachine\t\tmachine\t\t\t\t\t\t\t\t\t\t%s\t%s\t%s\t%s\t%s\n' "$now" "$pw" "$(cut -d' ' -f1 /proc/loadavg)" "$m" "$t" "${st:-}"
}

while :; do
  now=$(date +%s)
  declare -A seen=()
  {
    machine "$now"
    for d in /proc/[0-9]*; do
      p=${d#/proc/}
      read -r comm 2>/dev/null <"$d/comm" || continue
      [[ $comm =~ $re ]] || continue
      n=$(procname "$p") || continue
      [[ $n =~ ^(andromeda|noctalia|avahi-daemon|Xwayland|xwayland-satellite|pipewire|wireplumber|xdg-desktop-portal-andromeda) ]] || continue
      read -r stat 2>/dev/null <"$d/stat" || continue
      read -ra s <<<"${stat##*) }"
      cpu=$(( (s[11] + s[12]) * 1000 / tick ))
      read -r thr wk < <(cat "$d"/task/*/status 2>/dev/null | awk '/^Threads/{t=$2} /ctxt_switches/{w+=$2} END{print t, w}')
      fds=("$d"/fd/*)
      mem=$(awk '/^Pss:/{p=$2} /^Private_Dirty:/{d=$2} /^Anonymous:/{a=$2} END{printf "%d\t%d\t%d", p, d, a}' "$d/smaps_rollup" 2>/dev/null)
      g=$(gpu "$d/fdinfo")
      seen[$p]=1
      note=
      if [[ -z ${pname[$p]:-} ]]; then
        [[ -n ${known[$n]:-} ]] && note=restart
        known[$n]=1
        dc= dw=
      else
        dc=$((cpu - pcpu[$p])) dw=$((wk - pwk[$p]))
      fi
      pcpu[$p]=$cpu pwk[$p]=$wk pname[$p]=$n
      printf '%s\tproc\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t\t\t\t\t\t%s\n' "$now" "$p" "$n" "$dc" "$dw" "$thr" "${#fds[@]}" "$mem" "$g" "$note"
    done
    for p in "${!pname[@]}"; do
      [[ -n ${seen[$p]:-} ]] && continue
      printf '%s\tevent\t%s\t%s\t\t\t\t\t\t\t\t\t\t\t\t\t\t\texit\n' "$now" "$p" "${pname[$p]}"
      unset "pname[$p]" "pcpu[$p]" "pwk[$p]"
    done
  } >>"$tsv"
  unset seen
  sleep "$interval"
done
