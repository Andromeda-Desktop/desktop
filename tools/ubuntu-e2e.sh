#!/usr/bin/env bash
# Usage: tools/ubuntu-e2e.sh [ubuntu-version] [e2e-name...]
# The unit suites and the headless E2E scripts in a clean Ubuntu container (default 26.04), on the working tree
# (docs/ubuntu-port.md 4). No names: every script in tests/e2e. Build dirs stay in the output dir, so a rerun is
# incremental. NOCTALIA (a path inside the container, /src = the copied tree) overrides the shell binary.
# UBUNTU_BUILD_LINKER and UBUNTU_BUILD_DEBUG_INFO as in tools/ubuntu-build.sh.
# Output in ~/.cache/andromeda-ubuntu/e2e-<version>/src/: build.log, unit.log, e2e-failed.txt, e2e-logs/.
set -euo pipefail
VERSION=${1:-26.04}
shift || true
ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT=${XDG_CACHE_HOME:-$HOME/.cache}/andromeda-ubuntu/e2e-$VERSION
IMAGE=andromeda-e2e:ubuntu-$VERSION
cd "$ROOT"
scripts=(tests/e2e/*.sh)
if [[ $# -gt 0 ]]; then
  scripts=("${@%.sh}")
  scripts=("${scripts[@]/%/.sh}")
  scripts=("${scripts[@]/#/tests/e2e/}")
fi
# A wrong name fails here, not after the build.
ls "${scripts[@]}" > /dev/null
# UBUNTU_E2E_SHARD=2/4 (CI): every fourth script from the second on. Only the first shard runs the unit suites.
if [[ -n ${UBUNTU_E2E_SHARD:-} ]]; then
  mapfile -t scripts < <(printf '%s\n' "${scripts[@]}" | awk -v s="$UBUNTU_E2E_SHARD" '{ split(s, p, "/"); if (NR % p[2] == p[1] % p[2]) print }')
fi
mkdir -p "$OUT/src"
git -C "$ROOT" ls-files -co --exclude-standard -z -- . ':(exclude)link' |
  rsync -a --from0 --files-from=- "$ROOT/" "$OUT/src/"

# Kept between runs: compiled objects, Rust crates and libghostty (tools/ci-cache.sh keeps them for CI).
CACHE=$OUT/cache
mkdir -p "$CACHE"/{ccache,cargo,target,helpers} "$OUT/src/system/target"
link_bins=()
link_window=
for t in "${scripts[@]}"; do
  case ${t##*/} in
    link_clipboard.sh|link_control.sh|link_devices.sh|link_notifications.sh|link_notifications_sync.sh)
      link_bins+=(andromeda-linkd andromeda-link-phone andromeda-link-session) ;;
    link_calls.sh|link_files_shell.sh|link_media.sh|link_phone_page.sh|link_ring.sh|link_share_shell.sh|link_status_shell.sh|lock_call.sh)
      link_bins+=(andromeda-linkd andromeda-link-phone) ;;
    link_desk_mirror.sh|link_app.sh)
      link_bins+=(andromeda-linkd andromeda-link-phone)
      [[ ${t##*/} != link_app.sh ]] || link_bins+=(andromeda-link-session)
      link_window=1 ;;
    link_mirror.sh) link_bins+=(andromeda-linkd andromeda-link-phone andromeda-link-mirror) ;;
    link_apps.sh) link_bins+=(andromeda-link-apps) ;;
    quickshare_daemon.sh|quickshare_shell.sh) link_bins+=(andromeda-linkd andromeda-quickshare) ;;
    quickshare.sh) link_bins+=(andromeda-quickshare) ;;
  esac
done
link_mount=()
if ((${#link_bins[@]})); then
  [[ -f $ROOT/link/Cargo.toml ]] || { echo 'Link tests need the Link checkout: git submodule update --init link' >&2; exit 2; }
  mapfile -t link_bins < <(printf '%s\n' "${link_bins[@]}" | sort -u)
  mkdir -p "$OUT/src/link" "$CACHE/link-target"
  git -C "$ROOT/link" ls-files -co --exclude-standard -z |
    rsync -a --from0 --files-from=- "$ROOT/link/" "$OUT/src/link/"
  link_mount=(-v "$CACHE/link-target:/src/link/target" -e "LINK_BINS=${link_bins[*]}" -e "LINK_WINDOW=$link_window")
  if [[ -n $link_window ]]; then
    # Release Link is an external, statically linked application: use the desktop SDK named by
    # this Link checkout, not the desktop under test. The compositor/shell still come from ROOT.
    sdk_pin=$(cat "$ROOT/link/dist/window/libdesk-commit")
    [[ $sdk_pin =~ ^[0-9a-f]{40}$ ]] || { echo 'Invalid Link window SDK commit' >&2; exit 2; }
    sdk_src=$(mktemp -d "$OUT/link-window-sdk.XXXXXXXX")
    trap 'rm -rf -- "$sdk_src"' EXIT
    if ! git -C "$ROOT" cat-file -e "$sdk_pin^{commit}" 2>/dev/null; then
      # Shallow CI checkouts normally lack the historical SDK. Fetch only this object history;
      # leave HEAD, branches, tags, FETCH_HEAD and the working tree alone.
      git -C "$ROOT" fetch --no-tags --no-write-fetch-head --depth=1 origin "$sdk_pin"
    fi
    [[ $(git -C "$ROOT" rev-parse "$sdk_pin^{commit}") == "$sdk_pin" ]]
    git -C "$ROOT" archive "$sdk_pin" | tar -x -C "$sdk_src"
    link_mount+=(-v "$sdk_src:/link-window-sdk:ro")
  fi
fi
# The same switches as in tools/ubuntu-build.sh: mold, and no debug info (same code and checks). Without debug info an
# object does not name its build directory, so ccache serves the andromeda-ui of one app to every other.
build_env=()
[[ -z ${UBUNTU_BUILD_LINKER:-} ]] || build_env=(-e "CC_LD=$UBUNTU_BUILD_LINKER" -e "CXX_LD=$UBUNTU_BUILD_LINKER")
[[ ${UBUNTU_BUILD_DEBUG_INFO:-1} != 0 ]] || build_env+=(-e CFLAGS=-g0 -e CXXFLAGS=-g0 -e CARGO_PROFILE_DEV_DEBUG=0 -e CARGO_INCREMENTAL=0)

# The build image (tools/ubuntu-build.sh) plus the test-only libraries and the programs the E2E scripts call.
docker image inspect "andromeda-build:ubuntu-$VERSION" > /dev/null 2>&1 || {
  echo "no andromeda-build:ubuntu-$VERSION image: run tools/ubuntu-build.sh $VERSION first" >&2
  exit 2
}
source "$ROOT/tools/ubuntu-image.sh"
take_libghostty "$OUT/src" "$CACHE"
make_image andromeda-e2e "$VERSION" "andromeda-build:ubuntu-$VERSION" << EOF
FROM andromeda-build:ubuntu-$VERSION
RUN apt-get -o Acquire::Retries=5 update && apt-get install -y -qq --no-install-recommends \
  libei-dev libxcb-xtest0-dev libswscale-dev libva-dev dbus dbus-bin libglib2.0-bin grim wtype jq wl-clipboard foot imagemagick ffmpeg ffmpegthumbnailer pipewire pipewire-bin wireplumber \
  pulseaudio-utils gstreamer1.0-tools xdotool mpv flatpak libgl1-mesa-dri mesa-vulkan-drivers fonts-inter fonts-noto-core \
  fonts-noto-color-emoji python3-gi python3-dbus python3-pil gstreamer1.0-plugins-base gstreamer1.0-plugins-good \
  gstreamer1.0-plugins-bad gstreamer1.0-libav gstreamer1.0-pipewire qt6-base-dev qt6-wayland protobuf-compiler libprotobuf-dev libclang-dev xxd sound-theme-freedesktop playerctl zbar-tools zenity qt6-xdgdesktopportal-platformtheme \
  xkb-data gdb systemd procps iproute2 openssl tesseract-ocr tesseract-ocr-eng attr libnotify-bin libjpeg-turbo-progs python3-cairo bc xdg-desktop-portal xdg-utils gstreamer1.0-plugins-ugly at-spi2-core gir1.2-atspi-2.0
# The container runs as the caller's uid; dbus-daemon and id need it in the passwd database.
RUN groupadd -o -g $(id -g) e2e && useradd -o -u $(id -u) -g $(id -g) -d /tmp -M e2e
# A password to type, for the scripts that unlock (lock_plain.sh). Only in this throwaway image.
RUN echo e2e:andromeda-e2e | chpasswd && \
  printf 'auth required pam_unix.so\\naccount required pam_unix.so\\n' > /etc/pam.d/andromeda-lock
EOF

status=0
# Pass the host GPU and its render group; with no render node (GitHub runners) the compositor renders with llvmpipe
# into buffers from /dev/udmabuf (its only allocator without a DRM device).
gpu=(-e WLR_RENDERER_FORCE_SOFTWARE=1)
[[ ! -e /dev/udmabuf ]] || gpu+=(--device /dev/udmabuf --group-add "$(stat -c %g /dev/udmabuf)")
[[ -e /dev/dri/renderD128 ]] && gpu=(--device /dev/dri --group-add "$(stat -c %g /dev/dri/renderD128)")
# A simulated display (vkms) for the scripts that need a real vblank, when the caller loaded one (tests/e2e/late_latch.sh).
for card in /dev/dri/card*; do
  [[ $(readlink -f "/sys/class/drm/${card##*/}/device" 2> /dev/null) == *vkms* ]] || continue
  gpu+=(--device "$card" -e "VKMS_CARD=$card" --group-add "$(stat -c %g "$card")")
done
# quickshare and link_mirror unshare a user and net namespace, which the default seccomp profile refuses; the picture
# loaders' sandbox (bwrap) also mounts, which Docker's AppArmor profile refuses, and needs a /proc without masked paths.
# Root with CAP_SYS_ADMIN only until tools/ubuntu-e2e-session.sh has set up the user's cgroup and becomes that user.
docker run --rm --cgroupns=private --cap-add SYS_ADMIN --security-opt seccomp=unconfined --security-opt apparmor=unconfined --security-opt systempaths=unconfined "${gpu[@]}" -e HOME=/tmp --cpus "${UBUNTU_BUILD_CPUS:-6}" -v "$OUT/src:/src" -w /src \
  -v "$CACHE/ccache:/ccache" -e CCACHE_DIR=/ccache -e CCACHE_BASEDIR=/src -e CCACHE_NOHASHDIR=1 -e CCACHE_SLOPPINESS=pch_defines,time_macros,include_file_mtime,include_file_ctime -e CCACHE_MAXSIZE=3G -v "$CACHE/cargo:/tmp/.cargo" -v "$CACHE/target:/src/system/target" -v "$CACHE/helpers:/helpers" "${build_env[@]}" \
  "${link_mount[@]}" -e USER="$(id -un)" -e E2E_PASSWORD=andromeda-e2e -e "NOCTALIA=${NOCTALIA:-/src/shell/build-debug/andromeda-shell}" \
  -e SCRIPTS="${scripts[*]}" -e UBUNTU_E2E_SHARD -e PORTAL=/usr/libexec/xdg-desktop-portal "$IMAGE" tools/ubuntu-e2e-session.sh "$(id -u)" "$(id -g)" '
  set -o pipefail
  step() { echo "time: $((SECONDS / 60))m$((SECONDS % 60))s $1"; }
  # A setup that failed halfway leaves a dir without build.ninja; remove it and set up again. Setups mostly wait on one
  # core each, so they run side by side.
  setup() {
    local dir=$1 build=$1/$2
    shift 2
    [ -f "$build/build.ninja" ] || { rm -rf "$build" && meson setup "$@" "$build" "$dir"; }
  }
  ccache --zero-stats > /dev/null || true
  # Only the first shard runs the unit suites: they do not depend on the scripts.
  case ${UBUNTU_E2E_SHARD:-1/1} in 1/*) units=1 shell_tests=enabled ;; *) units= shell_tests=disabled ;; esac
  # An app builds its tests only for a script that starts one of them.
  tests_for() { case " $SCRIPTS " in *"/$1.sh "*) echo auto ;; *) echo disabled ;; esac; }
  # Compile the same Link client the release workflow ships before the expensive desktop build.
  # The official builder runs its own window tests and stages the executable beside the assets.
  if [ -n "${LINK_WINDOW:-}" ]; then
    export LINK_APP=/tmp/link-e2e-root/usr/lib/andromeda-link/andromeda-link-app
    PATH=/usr/lib/rust-1.97/bin:$PATH CARGO_TARGET_DIR=/src/link/target \
      link/dist/window/build.sh /link-window-sdk /tmp/link-e2e-root > /src/build.log 2>&1 || exit 10
    test -x "$LINK_APP" || { echo "Missing staged Link window: $LINK_APP" >> /src/build.log; exit 10; }
    step "pinned Link window"
  fi
  { # The apps, daemons and helpers the scripts start, at the paths they look for. Files and Terminal link libghostty-vt.
    tools/build-libghostty.sh || exit 10
    (cd system && PATH=/usr/lib/rust-1.97/bin:$PATH cargo build) & cargo=$!
    setups=()
    setup compositor build-debug --buildtype=debug -Dtests=enabled --force-fallback-for=wlroots-0.20,libliftoff \
      -Dwlroots:libliftoff=enabled -Dlibliftoff:default_library=static -Dlibliftoff:werror=false & setups+=($!)
    setup shell build-debug --buildtype=debug -Dtests=$shell_tests & setups+=($!)
    setup indexer build -Dtests=disabled & setups+=($!)
    setup andromeda-preview build-debug --buildtype=debug -Dtests=disabled & setups+=($!)
    # files_layout and files_actions time frames, so Files is optimized, as in a release.
    for dir in apps/files:debugoptimized apps/terminal:debug apps/viewer:debug apps/markup:debug apps/player:debug apps/editor:debug apps/time:debug apps/store:debug apps/wallpaper:debug; do
      case ${dir%:*} in
        apps/viewer) tests=$(tests_for viewer_save_changed) ;;
        apps/player) tests=$(tests_for player_windows) ;;
        *) tests=disabled ;;
      esac
      setup "${dir%:*}" build --buildtype="${dir#*:}" -Dtests=$tests & setups+=($!)
    done
    setup andromeda-app-kit build --buildtype=debug & setups+=($!)
    for pid in "${setups[@]}"; do wait "$pid" || exit 10; done
    step "set up" >&3
    # The Rust programs that meson builds compile in one kept dir: three projects hold those of the preview.
    export CARGO_TARGET_DIR=/helpers
    # -k0: one run shows every compile error, not only the first.
    meson compile -C compositor/build-debug --ninja-args=-k0 &&
      ninja -C compositor/build-debug meson-test-prereq && step compositor >&3 &&
      meson compile -C shell/build-debug --ninja-args=-k0 &&
      ninja -C shell/build-debug meson-test-prereq && step shell >&3 && # what only a test needs, such as the fake NVIDIA library
      meson compile -C indexer/build &&
      for dir in apps/files apps/terminal apps/viewer apps/markup apps/player apps/editor apps/time apps/store apps/wallpaper andromeda-app-kit; do meson compile -C $dir/build --ninja-args=-k0 || exit 10; done &&
      meson compile -C andromeda-preview/build-debug && step apps >&3 && wait "$cargo" && step system >&3
  } 3>&1 > /src/build.log 2>&1 || exit 10
  if [ -n "${LINK_BINS:-}" ]; then
    link_args=()
    for bin in $LINK_BINS; do
      case $bin in
        andromeda-linkd) package=link-daemon ;;
        andromeda-link-apps) package=link-mirror ;;
        andromeda-quickshare) package=link-quickshare ;;
        *) package=${bin#andromeda-} ;;
      esac
      link_args+=(-p "$package" --bin "$bin")
    done
    (cd link && PATH=/usr/lib/rust-1.97/bin:$PATH cargo build --locked --target-dir /src/link/target "${link_args[@]}") \
      >> /src/build.log 2>&1 || exit 10
    step Link
  fi
  if [ -n "$units" ]; then
    meson test -C compositor/build-debug --no-rebuild --print-errorlogs > /src/unit.log 2>&1 || unit=1
    meson test -C shell/build-debug --no-rebuild --print-errorlogs >> /src/unit.log 2>&1 || unit=1
    step "unit suites"
  fi
  # The job log says what failed and why; the whole logs are in the artifact.
  [ -z "${unit:-}" ] || grep -aE "^ *[0-9]+/[0-9]+ .* (FAIL|TIMEOUT|ERROR) " /src/unit.log | sort -u
  [ -z "${unit:-}" ] || grep -aE "check failed|CHECK.*failed|FAIL: |Assertion|terminate called|what\(\)|AddressSanitizer|runtime error" /src/unit.log | sort -u | head -n 20 | cut -c 1-400
  for t in $SCRIPTS; do
    if [ "${t##*/}" = logout.sh ]; then
      { [ -f compositor/build-asan/build.ninja ] || { rm -rf compositor/build-asan &&
          meson setup --buildtype=debug -Db_sanitize=address -Djemalloc=disabled --force-fallback-for=wlroots-0.20,libliftoff \
            -Dwlroots:libliftoff=enabled -Dlibliftoff:default_library=static -Dlibliftoff:werror=false compositor/build-asan compositor; }
        meson compile -C compositor/build-asan andromeda
      } >> /src/build.log 2>&1 || exit 10
      step "address sanitizer build"
      break
    fi
  done
  # Only the per-window integration scenario needs the private Player fixture.
  # Its target is deliberately excluded from normal app/package builds.
  for t in $SCRIPTS; do
    if [ "${t##*/}" = player_windows.sh ]; then
      { [ -f apps/player/build/build.ninja ] || {
          meson setup --buildtype=debug apps/player/build apps/player; }
        meson compile -C apps/player/build player_window_fixture
      } >> /src/build.log 2>&1 || exit 10
      break
    fi
  done
  # The job log says why a script failed: the end of its own log and of the app and daemon logs it wrote.
  why() {
    {
      tail -n 20 "$d/$1.log" | cut -c 1-400
      find artifacts -name "*.log" -size +0 -newer "$d/started" | sort | while read -r f; do
        echo "-- $f"
        sed "s/\x1b\[[0-9;]*m//g" "$f" | grep -avE "geometry (place|segment|chevron|chip|item|header-row|tab|view|surface)|\[(motion|render|surface)\]" | tail -n 40 | cut -c 1-600
      done
    } 2> /dev/null | sed "s/^/  /"
  }
  d=/tmp/andromeda-e2e; mkdir -p "$d"; : > /src/e2e-failed.txt
  # No script needs 15 minutes: one that takes them hangs.
  for t in $SCRIPTS; do
    n=$(basename "$t" .sh); ! grep -qx "$n" tests/e2e/helpers.txt || continue
    touch "$d/started"
    rc=0; timeout -k 10 900 bash "$t" > "$d/$n.log" 2>&1 || rc=$?
    case $rc in
      0) echo "pass $n" ;;
      77) echo "skip $n"; grep -m 1 "^SKIP:" "$d/$n.log" || true ;;
      *) echo "FAIL $n"; why "$n"; echo "$n" >> /src/e2e-failed.txt
        mkdir -p "/src/e2e-logs/$n"
        find artifacts -name "*.png" -newer "$d/started" -exec cp {} "/src/e2e-logs/$n/" \; ;;
    esac
  done
  step scripts
  mkdir -p /src/e2e-logs && cp "$d"/*.log /src/e2e-logs/ 2> /dev/null
  [ -z "${unit:-}" ] || exit 11
  [ ! -s /src/e2e-failed.txt ] || exit 12
' || status=$?
ccache_misses "$IMAGE" "$CACHE/ccache" > "$OUT/ccache-misses"
keep_libghostty "$OUT/src" "$CACHE"
# What failed and its last words, so the job log on GitHub answers without the artifact.
if [[ $status == 1[12] ]]; then
  grep -E "^ *[0-9]+/[0-9]+ .*(FAIL|TIMEOUT|ERROR)|check failed|_test: FAIL" "$OUT/src/unit.log" | head -n 40 || true
  while read -r name; do
    echo "--- $name"
    tail -n 15 "$OUT/src/e2e-logs/$name.log" || true
    # A script that starts the shell keeps its log in artifacts/<name with dashes>/.
    grep -aE "launcher|panel|WRN|ERR" "$OUT/src/artifacts/${name//_/-}/noctalia.log" 2> /dev/null | tail -n 40 | cut -c 1-300 || true
  done < "$OUT/src/e2e-failed.txt"
fi
case $status in
  0) echo "PASS: unit suites and E2E" ;;
  10) grep -aE -A4 "error:|undefined reference|ERROR:|^FAILED" "$OUT/src/build.log" | cut -c 1-300 | head -n 120 || true
    echo "FAIL build: $(tail -n 3 "$OUT/src/build.log")" ;;
  11) echo "FAIL unit suites: $OUT/src/unit.log; E2E failures: $(tr '\n' ' ' < "$OUT/src/e2e-failed.txt")" ;;
  12) echo "FAIL E2E: $(tr '\n' ' ' < "$OUT/src/e2e-failed.txt") (logs: $OUT/src/e2e-logs/)" ;;
  *) echo "FAIL: container exit $status" ;;
esac
exit "$status"
