#!/usr/bin/env bash
# Run the released baseline in its own guest: hosted runner Azure kernels lack udmabuf.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd -P)
mkdir -p "$root/vlc-ci-results"
out=$root/vlc-ci-results
scratch=$(mktemp -d)
vm=
trap 'if [[ -n "$vm" ]]; then kill "$vm" 2>/dev/null || true; wait "$vm" 2>/dev/null || true; fi; rm -rf "$scratch"' EXIT
sudo apt-get -o Acquire::Retries=5 update -qq
sudo apt-get install -y -qq --no-install-recommends qemu-system-x86 qemu-utils cloud-image-utils ovmf
mkdir -p "$scratch/shared/tests/e2e"
cp "$root/tests/headless.sh" "$scratch/shared/tests/"
cp "$root/tests/e2e/"{lib.sh,private-bus.conf,wait.sh,vlc_xwayland_menu.sh} "$scratch/shared/tests/e2e/"
# Guest output is isolated from the checkout and saved after QEMU stops.
sed -i 's|andromeda-wayland-0.sock" 5|andromeda-wayland-0.sock" 25|' "$scratch/shared/tests/e2e/lib.sh"
mkdir "$scratch/shared/out"
chmod 777 "$scratch/shared/out"
image=ubuntu-26.04-server-cloudimg-amd64.img
base=https://cloud-images.ubuntu.com/releases/26.04/release
curl --fail --location --retry 3 "$base/$image" -o "$scratch/$image"
curl --fail --location --retry 3 "$base/SHA256SUMS" -o "$scratch/SHA256SUMS"
(cd "$scratch"; grep -E "[ *]${image//./\\.}$" SHA256SUMS | sha256sum -c -)
qemu-img resize "$scratch/$image" 12G
cat > "$scratch/shared/guest.sh" <<'GUEST'
#!/bin/bash
set -euo pipefail
cd /mnt/vlc-ci
trap 'rc=$?; echo "$rc" > /mnt/vlc-ci/out/.guest.done.tmp; mv /mnt/vlc-ci/out/.guest.done.tmp /mnt/vlc-ci/out/guest.done; sync' EXIT
exec > >(tee -a out/guest.log) 2>&1
uname -a
export DEBIAN_FRONTEND=noninteractive
# A transient mirror sync gave us mismatched index sizes. HTTPS avoids any
# stale forwarding cache; refresh failed indexes explicitly before retrying.
sed -i -E 's@http://([[:alnum:].-]*ubuntu\.com)/ubuntu@https://\1/ubuntu@g' /etc/apt/sources.list.d/ubuntu.sources
for attempt in 1 2 3 4; do
  if apt-get -o Acquire::Retries=5 -o APT::Update::Error-Mode=any update; then break; fi
  [ "$attempt" -lt 4 ] || exit 100
  rm -rf /var/lib/apt/lists/partial/*
  sleep "$((attempt * 20))"
done
apt-get install -y --no-install-recommends curl
if ! modprobe udmabuf; then
  if [[ -e /var/lib/andromeda-vlc-ci-rebooted ]]; then
    echo "The upgraded guest kernel still cannot load udmabuf"
    exit 1
  fi
  # Cloud image kernels can be older than the live archive. Install the
  # complete current generic kernel, then continue under that kernel once.
  apt-get install -y --no-install-recommends linux-generic
  find /lib/modules/ -type f -name 'udmabuf.ko*' > out/udmabuf-modules.txt
  test -s out/udmabuf-modules.txt
  cat >/etc/systemd/system/andromeda-vlc-ci.service <<'UNIT'
[Unit]
Description=Resume the Andromeda VLC CI guest after its kernel upgrade
After=network-online.target cloud-final.service
Wants=network-online.target
[Service]
Type=oneshot
ExecStartPre=/usr/bin/mkdir -p /mnt/vlc-ci
ExecStartPre=/usr/bin/mount -t 9p -o trans=virtio,version=9p2000.L vlc-ci /mnt/vlc-ci
ExecStart=/usr/bin/bash /mnt/vlc-ci/guest.sh
TimeoutStartSec=20min
[Install]
WantedBy=multi-user.target
UNIT
  touch /var/lib/andromeda-vlc-ci-rebooted
  systemctl enable andromeda-vlc-ci.service
  trap - EXIT
  sync
  systemctl --no-block reboot || { echo 1 > out/guest.done; exit 1; }
  exit 0
fi
test -c /dev/udmabuf
chmod a+rw /dev/udmabuf
rel=https://github.com/Andromeda-Desktop/desktop/releases/download/v2026.12.3
pkgdir=$(mktemp -d)
chmod 755 "$pkgdir"
cd "$pkgdir"
for p in andromeda-compositor andromeda-shell; do
  curl --fail --location --retry 3 "$rel/${p}_2026.12.3_amd64.deb" -o "$p.deb"
done
sha256sum -c <<'SUMS'
c694ecf2681e06ec9831230ce1c0393ac4be60506f35d76e74d0dee7a1a54e99  andromeda-compositor.deb
67f299eff106ff15fe314a3d97ac19a19137eef9f3ab90f5b9d4a3c43bafe216  andromeda-shell.deb
SUMS
apt-get install -y --no-install-recommends ./andromeda-compositor.deb ./andromeda-shell.deb \
  vlc vlc-plugin-qt x11-utils xwayland dbus dbus-bin libglib2.0-bin jq grim libgl1-mesa-dri \
  mesa-vulkan-drivers fonts-noto-core
cd /mnt/vlc-ci
runuser -u ubuntu -- env OUT=/mnt/vlc-ci/out ANDROMEDA=/usr/bin/andromeda \
  NOCTALIA=/usr/bin/andromeda-shell WLR_RENDERER_FORCE_SOFTWARE=1 LP_NUM_THREADS=2 bash tests/e2e/vlc_xwayland_menu.sh
GUEST
cat > "$scratch/user-data" <<'CLOUD'
#cloud-config
users: [default]
runcmd:
  - [mkdir, -p, /mnt/vlc-ci]
  - [mount, -t, 9p, -o, "trans=virtio,version=9p2000.L", vlc-ci, /mnt/vlc-ci]
  - [bash, /mnt/vlc-ci/guest.sh]
CLOUD
printf 'instance-id: vlc-ci\nlocal-hostname: vlc-ci\n' > "$scratch/meta-data"
cloud-localds "$scratch/seed.img" "$scratch/user-data" "$scratch/meta-data"
cpu=(-accel tcg,thread=multi -cpu max)
if [[ -c /dev/kvm && -w /dev/kvm ]]; then cpu=(-accel kvm -cpu host); fi
cp /usr/share/OVMF/OVMF_VARS_4M.fd "$scratch/vars.fd"
qemu-system-x86_64 "${cpu[@]}" -machine q35 -smp 2 -m 4096 -display none -monitor none -serial "file:$out/guest-console.log" \
  -drive if=pflash,format=raw,readonly=on,file=/usr/share/OVMF/OVMF_CODE_4M.fd \
  -drive "if=pflash,format=raw,file=$scratch/vars.fd" \
  -drive "file=$scratch/$image,format=qcow2,if=virtio" -drive "file=$scratch/seed.img,format=raw,if=virtio,readonly=on" \
  -nic user,model=virtio-net-pci -virtfs "local,path=$scratch/shared,mount_tag=vlc-ci,security_model=mapped-xattr" > "$out/qemu.log" 2>&1 &
vm=$!
for ((i=0; i<330; i++)); do
  [[ ! -f "$scratch/shared/out/guest.done" ]] || break
  kill -0 "$vm" 2>/dev/null || break
  sleep 5
done
cp -r "$scratch/shared/out/." "$out/"
for f in "$out/guest-console.log" "$out/guest.log" "$out/automatic-calls.txt"; do
  [[ ! -f "$f" ]] || { echo "=== $f ==="; tail -n 70 "$f"; }
done
[[ -f "$out/guest.done" ]] || { echo "Ubuntu guest did not complete"; exit 1; }
exit "$(cat "$out/guest.done")"
