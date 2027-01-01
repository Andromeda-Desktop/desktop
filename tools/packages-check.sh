#!/usr/bin/env bash
set -euo pipefail

if [[ ${1:-} != --container ]]; then
  (($# == 2)) || { echo "usage: PACKAGES_CHECK_LOG_DIR=LOGDIR $0 arch|26.04|mint|pop|testing DIR" >&2; exit 2; }
  case $1 in
    arch) image=archlinux:base-devel ;;
    26.04 | mint | pop) image=ubuntu:26.04 ;;
    testing) image=debian:testing ;;
    *) echo "unsupported base: $1" >&2; exit 2 ;;
  esac
  [[ -z ${CI:-} ]] || image=ghcr.io/andromeda-desktop/desktop-ci/$image
  root=$(cd "$(dirname "$0")/.." && pwd -P)
  packages=$(realpath "$2")
  [[ -d $packages ]] || { echo "package directory does not exist: $packages" >&2; exit 2; }
  run_logs=${PACKAGES_CHECK_LOG_DIR:-packages-check-logs/$1}
  mkdir -p "$run_logs"
  run_logs=$(mktemp -d "$(realpath "$run_logs")/run.XXXXXXXX")
  chmod 755 "$run_logs"
  echo "package check logs: $run_logs"
  device=()
  if [[ -c /dev/udmabuf ]]; then
    device=(--device /dev/udmabuf --group-add "$(stat -c %g /dev/udmabuf)")
  fi
  run_container() {
    docker run --rm --init --network host --cap-add SYS_NICE "${device[@]}" \
      -v "$root:/src:ro" -v "$packages:/packages:ro" -v "$run_logs:/logs" \
      -e DEBIAN_FRONTEND=noninteractive "$image" bash /src/tools/packages-check.sh --container "$1" "$2" \
      2> >(tee "$run_logs/$2-container.log" >&2)
  }
  run_container "$1" clean & clean_pid=$!
  run_container "$1" update & update_pid=$!
  result=0
  wait "$clean_pid" || result=1
  wait "$update_pid" || result=1
  exit "$result"
fi

base=$2 mode=$3
export LC_ALL=C.UTF-8
cd /src
# shellcheck source=install.sh
source ./install.sh
work=$(mktemp -d)
old_session=
step_name='' step_started=0 step_log=''
# A step that fails ends the script with its output still going to its log, so the verdict needs the real output.
exec 3>&1 4>&2
cleanup() {
  local status=$?
  if ((status)) && [[ -n $step_name ]]; then
    printf '%s %s FAIL %ss (%s)\n' "$base" "$step_name" "$((SECONDS - step_started))" "$step_log" >&3
    tail -n 60 "$step_log" >&4
  fi
  if [[ -n $old_session ]]; then
    kill "$old_session" 2>/dev/null || true
    wait "$old_session" 2>/dev/null || true
  fi
  exit "$status"
}
trap cleanup EXIT
trap 'exit 1' INT TERM

step() {
  step_name=$1 step_started=$SECONDS step_log=/logs/$1.log
  shift
  "$@" > "$step_log" 2>&1
  printf '%s %s PASS %ss\n' "$base" "$step_name" "$((SECONDS - step_started))"
  step_name=
}

check() { python3 /src/tools/packages_check.py "$base" "$@"; }

pacman_transaction() {
  local transaction=$work/pacman.log
  pacman --noconfirm "$@" 2>&1 | tee "$transaction"
  # Pacman can commit a transaction after a package script or hook returns nonzero.
  if grep -Ei '(^error:|command failed to execute correctly)' "$transaction"; then return 1; fi
}

# Mint and Pop!_OS as they meet our packages: Ubuntu 26.04 with their name, repository and own system parts.
derivative() {
  local own=()
  case $base in
    mint)
      echo 'deb [trusted=yes] http://packages.linuxmint.com adrien main upstream import backport' > /etc/apt/sources.list.d/derivative.list
      printf 'Package: *\nPin: release o=linuxmint\nPin-Priority: 700\n' > /etc/apt/preferences.d/derivative
      own=(mintsystem mint-info-cinnamon)
      sed -i 's/^ID=.*/ID=linuxmint/; s/^ID_LIKE=.*/ID_LIKE="ubuntu debian"/; s/^VERSION_ID=.*/VERSION_ID="27"/' /etc/os-release
      ;;
    pop)
      # Its settings package edits the source under this name, and brings Pop!_OS's own os-release.
      printf '%s\n' 'Types: deb' 'URIs: http://apt.pop-os.org/release' 'Suites: resolute' 'Components: main' 'Trusted: yes' \
        > /etc/apt/sources.list.d/pop-os-release.sources
      printf 'Package: *\nPin: release o=pop-os-release\nPin-Priority: 1001\n' > /etc/apt/preferences.d/derivative
      own=(pop-default-settings system76-power cosmic-greeter greetd)
      ;;
    *) return 0 ;;
  esac
  apt_refresh
  apt-get dist-upgrade -y --allow-downgrades
  apt-get install -y --no-install-recommends "${own[@]}"
}

distribution() {
  if [[ $base == arch ]]; then
    pacman-key --init
    pacman-key --populate archlinux
    pacman_transaction -Syu --needed python
  else
    apt_refresh
    derivative
    apt-get install -y --no-install-recommends python3 binutils
  fi
  check snapshot > "$work/distro"
}

packages() {
  local name file manifest
  manifest=$(check list "$@")
  names=() files=()
  while IFS=$'\t' read -r name file; do
    names+=("$name")
    files+=("$file")
  done <<< "$manifest"
}

assert_configured() {
  if [[ $base != arch ]]; then
    local audit
    audit=$(dpkg --audit)
    [[ -z $audit ]] || { echo "$audit"; return 1; }
    apt-get check
  fi
}

clean_install() {
  distribution
  packages --clean
  echo 'Clean install excludes andromeda (requires Link), the separately released Link packages, and debug symbols (runtime does not use them).'
  if [[ $base == arch ]]; then
    pacman_transaction -U "${files[@]}"
  else
    apt-get install -y "${files[@]}"
  fi
  assert_configured
  check audit --before "$work/distro" --clean
  [[ $base != pop ]] || dpkg-query -W -f '${db:Status-Status}\n' system76-power | grep -x installed
}

session_tools() {
  if [[ $base == arch ]]; then
    pacman_transaction -S --needed dbus glib2 mesa
  else
    apt-get install -y --no-install-recommends dbus-daemon libglib2.0-bin libgl1-mesa-dri libegl-mesa0
  fi
  useradd -M -s /bin/bash package-check
}

start_check() {
  local filter=()
  [[ $1 != clean ]] || filter=(--clean)
  check scan "${filter[@]}" > "/logs/$1-elf.log" 2>&1 || { tail -n 60 "/logs/$1-elf.log"; return 1; }
  if [[ $1 == clean ]]; then session_tools; fi
  python3 /src/tools/packages_check_session.py "$base" "/logs/$1-session"
}

published_install() {
  local published prefix='' names=()
  distribution
  if [[ $base == arch ]]; then
    configure_repository
    pacman_transaction -Sy
    published=$(pacman -Sl andromeda | awk '{print $2}')
    prefix=andromeda/
  else
    apt-get install -y --no-install-recommends ca-certificates curl gnupg apt-utils dpkg-dev
    configure_repository
    published=$(apt-cache dumpavail | awk '$1 == "Package:" {print $2}')
  fi
  published=$(awk '/^(andromeda($|-)|xdg-desktop-portal-andromeda)/ && !/-(debug|dbgsym)$/' <<< "$published" | sort -u)
  if ! grep -qxF andromeda <<< "$published"; then
    echo 'The signed repository did not offer andromeda'
    return 1
  fi
  mapfile -t names <<< "$published"
  if [[ $base == arch ]]; then
    pacman_transaction -Su "${names[@]/#/$prefix}"
  else
    apt-get install -y "${names[@]}"
  fi
  session_tools
  assert_configured
  check snapshot > /logs/before-versions.tsv
}

candidate_repository() {
  local repo=/var/tmp/packages-check-repo keyring=$work/sign key file
  local staged=()
  mkdir -m 755 "$repo"
  mkdir -m 700 "$keyring"
  gpg --homedir "$keyring" --batch --passphrase '' --quick-generate-key 'Andromeda Package Check' ed25519 sign 1d
  key=$(gpg --homedir "$keyring" --batch --with-colons --list-keys | awk -F: '$1 == "fpr" { print $10 }')
  gpg --homedir "$keyring" --armor --export "$key" > "$repo/key.asc"
  for file in "${files[@]}"; do
    staged+=("$repo/${file##*/}")
    ln -s "$file" "${staged[-1]}"
  done
  if [[ $base == arch ]]; then
    pacman-key --add "$repo/key.asc"
    pacman-key --lsign-key "$key"
    for file in "${staged[@]}"; do
      gpg --homedir "$keyring" --batch --detach-sign "$file"
    done
    GNUPGHOME=$keyring repo-add --sign --key "$key" "$repo/candidate.db.tar.gz" "${staged[@]}"
    awk -v repo="$repo" '/^\[core\]$/ && !added {
      printf "[candidate]\nSigLevel = Required\nServer = file://%s\n\n", repo; added = 1
    } { print } END { if (!added) exit 1 }' /etc/pacman.conf > "$work/pacman.conf"
    install -m 644 "$work/pacman.conf" /etc/pacman.conf
  else
    (
      cd "$repo"
      dpkg-scanpackages . /dev/null > Packages
      apt-ftparchive -o 'APT::FTPArchive::Release::Origin=Andromeda Package Check' release . > Release
      gpg --homedir "$keyring" --batch --clearsign -o InRelease Release
    )
    printf 'deb [signed-by=%s/key.asc] file:%s ./\n' "$repo" "$repo" > /etc/apt/sources.list.d/00-packages-check.list
    printf 'Package: *\nPin: release o=Andromeda Package Check\nPin-Priority: 1000\n' > /etc/apt/preferences.d/packages-check
    apt_refresh
  fi
}

update_install() {
  packages
  candidate_repository
  if [[ $base == arch ]]; then
    pacman_transaction -Syu "${names[@]/#/candidate/}"
  else
    apt-get -y dist-upgrade
  fi
  assert_configured
  check snapshot > /logs/after-versions.tsv
  check audit --before /logs/before-versions.tsv
  find / -xdev \( -name '*.pacnew' -o -name '*.dpkg-dist' \) -print > /logs/config-leftovers.txt
  if [[ -s /logs/config-leftovers.txt ]]; then
    cat /logs/config-leftovers.txt
    return 1
  fi
}

start_old() {
  python3 /src/tools/packages_check_session.py "$base" /logs/old-session --upgrade "$work" > /logs/old-session.log 2>&1 &
  old_session=$!
  if ! tools/wait.sh --file "$work/old-ready" --timeout 65; then cat /logs/old-session.log; return 1; fi
}

check_mixed() {
  echo ready > "$work/updated"
  if ! wait "$old_session"; then cat /logs/old-session.log; return 1; fi
  old_session=
  cat /logs/old-session.log
}

if [[ $mode == clean ]]; then
  step clean clean_install
  step clean-start start_check clean
else
  step published published_install
  step old-start start_old
  step update update_install
  step mixed check_mixed
  step update-start start_check update
fi
