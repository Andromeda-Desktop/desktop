#!/usr/bin/env bash
# The harness checks on a machine without a GPU or a desktop session (.github/workflows/check-compositor.yml).
#   ci.sh pack FILE      packs what the checks need of compositor/build-debug, without debug info, into FILE (.tar.zst)
#   ci.sh packages PKGS  downloads the container's packages and their database into the directory PKGS, once for all shards
#   ci.sh run K/N DIR PKGS
#                        runs shard K of N against the unpacked compositor/build-debug in an Arch container with the
#                        packages of PKGS; the log, the durations and the runtime directories of failed checks land in DIR
set -euo pipefail
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd -P)
IMAGE=${CHECKS_IMAGE:-ghcr.io/andromeda-desktop/desktop-ci/archlinux:base-devel}
# What the compositor, its Xwayland and the clients load, the programs the checks call and Mesa's software renderer.
PACKAGES=(cairo dbus fontconfig foot glib2 grim gtk4 harfbuzz imagemagick jemalloc jq lcms2 libdisplay-info libei libglvnd
  libinput librsvg libxkbcommon libxml2 lua mesa pango pixman procps-ng python python-dbus python-gobject python-pillow
  ripgrep seatd ttf-dejavu tomlplusplus wayland wl-clipboard xcb-util-errors xcb-util-renderutil xcb-util-wm xorg-xwayland)

case ${1:-} in
  pack)
    out=$(realpath -m "$2")
    stage=$(mktemp -d "${TMPDIR:-/var/tmp}/compositor-checks.XXXXXX")
    trap 'rm -rf "$stage"' EXIT
    cd "$ROOT/compositor"
    find build-debug \( -name '*.p' -o -name meson-private -o -name meson-info -o -name meson-logs \) -prune -o \
      \( -type f -o -type l \) ! -name '*.o' ! -name '*.a' ! -name '*.d' ! -name '*.ninja' ! -name '.ninja*' ! -name compile_commands.json -print0 |
      cpio --null --pass-through --make-directories --quiet "$stage"
    find "$stage" -type f \( -perm -u+x -o -name '*.so*' \) -print0 | xargs -0 -r -n1 -P"$(nproc)" strip --strip-debug 2> /dev/null || true
    printf '%s\n' "$ROOT" > "$stage/build-debug/source-root"
    tar -C "$stage" -c build-debug | zstd -q -T0 -10 -f -o "$out"
    ls -lh "$out"
    ;;
  packages)
    mkdir -p "$2"
    docker run --rm -v "$(realpath "$2"):/packages" -e USER_ID="$(id -u)" "$IMAGE" bash -c '
      set -euo pipefail
      trap "chown -R \"$USER_ID\" /packages" EXIT
      pacman -Syuw --noconfirm --needed --cachedir /packages "$@"
      cp -r /var/lib/pacman/sync /packages/
    ' _ "${PACKAGES[@]}"
    du -sh "$2"
    ;;
  run)
    shard=$2
    packages=$(realpath "$4")
    [[ -d $packages/sync ]] || { echo "ci.sh: no packages in $4; run ci.sh packages first" >&2; exit 1; }
    mkdir -p "$3"
    logs=$(realpath "$3")
    [[ -e /dev/udmabuf ]] || { echo "ci.sh: no /dev/udmabuf; the software renderer has nowhere to draw" >&2; exit 1; }
    [[ -x $ROOT/compositor/build-debug/andromeda ]] || { echo "ci.sh: no compositor/build-debug; unpack the build first" >&2; exit 1; }
    # A debug build reads its translations from the source path it was built in.
    source_root=$(< "$ROOT/compositor/build-debug/source-root")
    # CHECKS_CPUS holds the container to a runner's cores on a larger machine. Each compositor also draws on the processor,
    # so only half as many checks as cores run at once.
    cpus=${CHECKS_CPUS:-$(nproc)}
    docker run --rm --security-opt seccomp=unconfined --device /dev/udmabuf --shm-size=1g --cpus "$cpus" \
      -v "$ROOT:$source_root" -v "$logs:/logs" -v "$packages:/packages:ro" -w "$source_root/compositor" \
      -e CI=1 -e WLR_RENDERER_FORCE_SOFTWARE=1 -e CHECK_JOBS="${CHECK_JOBS:-$(((cpus + 1) / 2))}" -e SHARD="$shard" -e NAMES="${NAMES:-}" -e USER_ID="$(id -u)" -e UDMABUF_GROUP="$(stat -c %g /dev/udmabuf)" \
      "$IMAGE" bash -c '
        set -euo pipefail
        cp /packages/sync/* /var/lib/pacman/sync/
        pacman -Su --noconfirm --needed --cachedir /packages "$@" > /logs/pacman.log 2>&1 || { tail -n 20 /logs/pacman.log; exit 1; }
        echo "packages ready after ${SECONDS}s"
        getent passwd "$USER_ID" > /dev/null || useradd -o -m -u "$USER_ID" checks
        getent group "$UDMABUF_GROUP" > /dev/null || groupadd -g "$UDMABUF_GROUP" udmabuf
        usermod -aG "$UDMABUF_GROUP" "$(id -nu "$USER_ID")"
        chown "$USER_ID" /logs
        # The part of the run in which some process waited for a processor.
        waited() { awk "/^some/ { sub(/.*total=/, \"\"); print }" /proc/pressure/cpu 2> /dev/null || echo 0; }
        waited_before=$(waited) started=${EPOCHREALTIME/./}
        status=0
        # NAMES splits into name fragments.
        export CHECK_DURATIONS_FILE=/logs/durations
        su "$(id -nu "$USER_ID")" -c "bash tests/harness/check.sh ./build-debug/andromeda --shard \"\$SHARD\" \$NAMES" 2>&1 |
          tee /logs/checks.log || status=$?
        echo "processes waited for a processor in $((($(waited) - waited_before) * 100 / (${EPOCHREALTIME/./} - started))) % of the run" | tee -a /logs/checks.log
        # What failed checks left behind: compositor and client logs.
        find /tmp -maxdepth 1 -name "umv.*" -type d -print0 | tar -C / --null -T - --ignore-failed-read -czf /logs/failed-checks.tar.gz 2> /dev/null || true
        chown -R "$USER_ID" /logs
        exit $status
      ' _ "${PACKAGES[@]}"
    ;;
  *)
    sed -n '3,7s/^# *//p' "${BASH_SOURCE[0]}" >&2
    exit 2
    ;;
esac
