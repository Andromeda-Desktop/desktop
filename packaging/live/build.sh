#!/usr/bin/env bash
# Builds the image people try Andromeda Desktop from, out of the released packages:
#   packaging/live/build.sh OUT [early|stable]
# Runs as root on Arch Linux with archiso installed; .github/workflows/live-image.yml gives it that. OUT gets the image,
# its checksum, and the list of every package inside with its version and licence. README.md explains the choices.
# ANDROMEDA_LIVE_WORK is the work directory (about 10 GB), ANDROMEDA_LIVE_LEVEL the zstd level (19; 3 for a quick try).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
out=$(realpath -m "${1:?usage: build.sh OUT [early|stable]}")
work=${ANDROMEDA_LIVE_WORK:-/var/tmp/andromeda-live}

# shellcheck source=install.sh
source "$root/install.sh" # its KEY and the addresses of both channels; it also sets channel
channel=${2:-early}
case $channel in
  early) repo=$EARLY_REPO ;;
  stable) repo=$STABLE_REPO ;;
  *) echo "the channel is early or stable, not $channel" >&2; exit 2 ;;
esac

rm -rf "$work"
mkdir -p "$work" "$out"
profile=$work/profile
cp -a "$here/profile" "$profile"
sed -i "s|%ANDROMEDA_REPO%|$repo|" "$profile/pacman.conf"
cp "$profile/pacman.conf" "$profile/airootfs/etc/pacman.conf"

# The packages are checked against the release key this source tree carries, not one from the network.
[[ $(gpg --show-keys --with-colons "$root/andromeda-release.asc" | awk -F: '/^fpr/ { print $10; exit }') == "$KEY" ]] \
  || { echo "andromeda-release.asc is not the release key of install.sh" >&2; exit 1; }
pacman-key --add "$root/andromeda-release.asc"
pacman-key --lsign-key "$KEY"
install -Dm644 "$root/andromeda-release.asc" "$profile/airootfs/usr/share/andromeda-live/andromeda-release.asc"

mkdir -p "$work/db"
pacman --config "$profile/pacman.conf" --dbpath "$work/db" --logfile /dev/null -Sy
version=$(pacman --config "$profile/pacman.conf" --dbpath "$work/db" -Sp --print-format %v andromeda | tail -n 1)
version=${version#*:}
export ANDROMEDA_VERSION=${version%-*}
echo "Andromeda Desktop $ANDROMEDA_VERSION ($channel)"

# One date for every file, so that the same packages give the same image.
SOURCE_DATE_EPOCH=${SOURCE_DATE_EPOCH:-$(git -c safe.directory='*' -C "$root" log -1 --format=%ct)}
export SOURCE_DATE_EPOCH
mkarchiso -v -w "$work/iso" -o "$out" "$profile"

name=Andromeda-Desktop-live-$ANDROMEDA_VERSION-x86_64
{
  printf 'Package\tVersion\tMB installed\tLicence\tHome page\n'
  # pacman's own records: a %FIELD% line, then its values, then an empty line.
  awk -v OFS='\t' '
    function row() { if (v["NAME"]) print v["NAME"], v["VERSION"], sprintf("%.1f", v["SIZE"] / 1e6), v["LICENSE"], v["URL"]; delete v }
    FNR == 1 { row() }
    /^%.*%$/ { field = substr($0, 2, length($0) - 2); next }
    NF { v[field] = v[field] (v[field] ? ", " : "") $0 }
    END { row() }' "$work"/iso/x86_64/airootfs/var/lib/pacman/local/*/desc | LC_ALL=C sort
} > "$out/$name.packages.tsv"
(cd "$out" && sha256sum "$name.iso" > "$name.iso.sha256")
ls -l "$out"
