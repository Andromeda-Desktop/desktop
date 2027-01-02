#!/usr/bin/env bash
# shellcheck disable=SC2034
# What mkarchiso builds (archiso, docs/README.profile.rst). build.sh sets ANDROMEDA_VERSION from the desktop package.
iso_name="Andromeda-Desktop-live"
iso_label="ANDROMEDA_DESKTOP"
iso_publisher="Andromeda Desktop <https://github.com/Andromeda-Desktop/desktop>"
iso_application="Andromeda Desktop, to try from a USB stick"
iso_version="${ANDROMEDA_VERSION:?run build.sh}"
install_dir="andromeda"
buildmodes=('iso')
bootmodes=('bios.syslinux' 'uefi.systemd-boot')
pacman_conf="pacman.conf"
airootfs_image_type="squashfs"
# zstd, not xz: a slow processor unpacks it several times faster, and every program starts from this image.
airootfs_image_tool_options=('-comp' 'zstd' '-Xcompression-level' "${ANDROMEDA_LIVE_LEVEL:-19}" '-b' '256K')
file_permissions=(
  ["/etc/shadow"]="0:0:400"
  ["/etc/gshadow"]="0:0:400"
  ["/etc/sudoers.d"]="0:0:750"
  ["/etc/sudoers.d/live"]="0:0:440"
  ["/usr/lib/andromeda-live/welcome"]="0:0:755"
  ["/usr/lib/andromeda-live/finish"]="0:0:755"
  ["/usr/lib/andromeda-live/failed"]="0:0:755"
  ["/usr/lib/andromeda-live/watch"]="0:0:755"
)
# copytoram=n: a copy to memory first would double the start from a slow stick and take 2 GB of a small computer's memory.
# cow_spacesize: what someone saves while trying lives in memory, half of it at most.
# systemd.condition_needs_update=0: the image is complete; without it every start rebuilds the library cache first.
# systemd.gpt_auto=0: no partition of the computer's own disks is used, swap included.
kernel_params_x86_64="copytoram=n cow_spacesize=50% systemd.gpt_auto=0 systemd.condition_needs_update=0 quiet splash loglevel=3 systemd.show_status=auto vt.global_cursor_default=0"
