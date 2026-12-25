#!/usr/bin/env bash
# Usage: tools/ubuntu-e2e.sh [ubuntu-version] [e2e-name...]
# The unit suites and the headless E2E scripts in a clean Ubuntu container (default 26.04), on the working tree
# (docs/ubuntu-port.md 4). No names: every script in tests/e2e. Build dirs stay in the output dir, so a rerun is
# incremental. NOCTALIA (a path inside the container, /src = the copied tree) overrides the shell binary.
# Output in ~/.cache/andromeda-ubuntu/e2e-<version>/src/: build.log, unit.log, e2e-failed.txt, e2e-logs/.
set -euo pipefail
VERSION=${1:-26.04}
shift || true
ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT=${XDG_CACHE_HOME:-$HOME/.cache}/andromeda-ubuntu/e2e-$VERSION
IMAGE=andromeda-e2e:ubuntu-$VERSION
mkdir -p "$OUT/src"
# Tracked and new files without the Link submodule; rsync keeps the build dirs and the wrap download.
git -C "$ROOT" ls-files -co --exclude-standard -z | grep -zv '^link/' |
  rsync -a --from0 --files-from=- "$ROOT/" "$OUT/src/"

# The build image (tools/ubuntu-build.sh) plus the test-only libraries and the programs the E2E scripts call.
docker image inspect "andromeda-build:ubuntu-$VERSION" > /dev/null 2>&1 || {
  echo "no andromeda-build:ubuntu-$VERSION image: run tools/ubuntu-build.sh $VERSION first" >&2
  exit 2
}
docker build --progress=plain -t "$IMAGE" - << EOF
FROM andromeda-build:ubuntu-$VERSION
RUN apt-get -o Acquire::Retries=5 update && apt-get install -y -qq --no-install-recommends \
  libei-dev libxcb-xtest0-dev dbus dbus-bin libglib2.0-bin grim wtype jq wl-clipboard foot imagemagick ffmpeg pipewire pipewire-bin wireplumber \
  pulseaudio-utils gstreamer1.0-tools xdotool mpv flatpak libgl1-mesa-dri mesa-vulkan-drivers fonts-inter fonts-noto-core \
  fonts-noto-color-emoji python3-gi python3-dbus python3-pil gstreamer1.0-plugins-base gstreamer1.0-plugins-good \
  gstreamer1.0-plugins-bad gstreamer1.0-libav \
  xkb-data gdb systemd procps iproute2 tesseract-ocr tesseract-ocr-eng attr libnotify-bin libjpeg-turbo-progs python3-cairo bc xdg-desktop-portal xdg-utils gstreamer1.0-plugins-ugly at-spi2-core gir1.2-atspi-2.0
# The container runs as the caller's uid; dbus-daemon and id need it in the passwd database.
RUN groupadd -o -g $(id -g) e2e && useradd -o -u $(id -u) -g $(id -g) -d /tmp -M e2e
EOF

names=("$@")
scripts=tests/e2e/*.sh
if [[ ${#names[@]} -gt 0 ]]; then scripts=$(printf 'tests/e2e/%s.sh ' "${names[@]}"); fi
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
# quickshare and link_mirror unshare a user and net namespace; the default seccomp profile refuses it.
docker run --rm --security-opt seccomp=unconfined --user "$(id -u):$(id -g)" "${gpu[@]}" -e HOME=/tmp --cpus "${UBUNTU_BUILD_CPUS:-6}" -v "$OUT/src:/src" -w /src \
  -e USER="$(id -un)" -e NOCTALIA -e SCRIPTS="$scripts" -e PORTAL=/usr/libexec/xdg-desktop-portal "$IMAGE" bash -c '
  set -o pipefail
  # A setup that failed halfway leaves a dir without build.ninja; remove it and set up again.
  { [ -f compositor/build-debug/build.ninja ] || { rm -rf compositor/build-debug &&
      meson setup --buildtype=debug -Dtests=enabled --force-fallback-for=wlroots-0.20,libliftoff \
        -Dwlroots:libliftoff=enabled -Dlibliftoff:default_library=static -Dlibliftoff:werror=false compositor/build-debug compositor; }
    [ -f shell/build-debug/build.ninja ] || { rm -rf shell/build-debug && meson setup --buildtype=debug shell/build-debug shell; }
    [ -f indexer/build/build.ninja ] || { rm -rf indexer/build && meson setup indexer/build indexer; }
    # The apps, daemons and helpers the scripts start, at the paths they look for. Files and Terminal link libghostty-vt.
    tools/build-libghostty.sh &&
    # files_layout and files_actions time frames, so Files is optimized, as in a release.
    for dir in apps/files:debugoptimized apps/terminal:debug apps/viewer:debug apps/player:debug apps/time:debug apps/store:debug libdesk-app:debug; do
      type=${dir#*:} dir=${dir%:*}
      [ -f $dir/build/build.ninja ] || { rm -rf $dir/build && meson setup --buildtype=$type $dir/build $dir; } || exit 10
    done
    [ -f andromeda-preview/build-debug/build.ninja ] || { rm -rf andromeda-preview/build-debug &&
      meson setup --buildtype=debug andromeda-preview/build-debug andromeda-preview; }
    # -k0: one run shows every compile error, not only the first.
    meson compile -C compositor/build-debug --ninja-args=-k0 && meson compile -C shell/build-debug --ninja-args=-k0 &&
      ninja -C shell/build-debug meson-test-prereq && # what only a test needs, such as the fake NVIDIA library
      meson compile -C indexer/build &&
      for dir in apps/files apps/terminal apps/viewer apps/player apps/time apps/store libdesk-app; do meson compile -C $dir/build --ninja-args=-k0 || exit 10; done &&
      meson compile -C andromeda-preview/build-debug && (cd system && cargo build)
  } > /src/build.log 2>&1 || exit 10
  { meson test -C compositor/build-debug --no-rebuild --print-errorlogs
    meson test -C shell/build-debug --no-rebuild --print-errorlogs
  } > /src/unit.log 2>&1 || unit=1
  # The job log says what failed and why; the whole logs are in the artifact.
  [ -z "${unit:-}" ] || grep -aE "^ *[0-9]+/[0-9]+ .* (FAIL|TIMEOUT|ERROR) " /src/unit.log | sort -u
  [ -z "${unit:-}" ] || grep -aE "check failed|FAIL: |Assertion|terminate called|what\(\)|AddressSanitizer|runtime error" /src/unit.log | sort -u | head -n 20 | cut -c 1-400
  for t in $SCRIPTS; do
    if [ "${t##*/}" = logout.sh ]; then
      { [ -f compositor/build-asan/build.ninja ] || { rm -rf compositor/build-asan &&
          meson setup --buildtype=debug -Db_sanitize=address -Djemalloc=disabled --force-fallback-for=wlroots-0.20,libliftoff \
            -Dwlroots:libliftoff=enabled -Dlibliftoff:default_library=static -Dlibliftoff:werror=false compositor/build-asan compositor; }
        meson compile -C compositor/build-asan andromeda
      } >> /src/build.log 2>&1 || exit 10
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
        sed "s/\x1b\[[0-9;]*m//g" "$f" | grep -avE "geometry (place|segment|chevron|chip|item|header-row|tab|view|surface)|\[(motion|render|surface)\]" | tail -n 40 | cut -c 1-200
      done
    } 2> /dev/null | sed "s/^/  /"
  }
  d=/tmp/andromeda-e2e; mkdir -p "$d"; : > /src/e2e-failed.txt
  for t in $SCRIPTS; do
    n=$(basename "$t" .sh); ! grep -qx "$n" tests/e2e/helpers.txt || continue
    touch "$d/started"
    rc=0; bash "$t" > "$d/$n.log" 2>&1 || rc=$?
    case $rc in 0) echo "pass $n" ;; 77) echo "skip $n" ;; *) echo "FAIL $n"; why "$n"; echo "$n" >> /src/e2e-failed.txt ;; esac
  done
  mkdir -p /src/e2e-logs && cp "$d"/*.log /src/e2e-logs/ 2> /dev/null
  [ -z "${unit:-}" ] || exit 11
  [ ! -s /src/e2e-failed.txt ] || exit 12
' || status=$?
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
  10) echo "FAIL build: $(tail -n 3 "$OUT/src/build.log")" ;;
  11) echo "FAIL unit suites: $OUT/src/unit.log; E2E failures: $(tr '\n' ' ' < "$OUT/src/e2e-failed.txt")" ;;
  12) echo "FAIL E2E: $(tr '\n' ' ' < "$OUT/src/e2e-failed.txt") (logs: $OUT/src/e2e-logs/)" ;;
  *) echo "FAIL: container exit $status" ;;
esac
exit "$status"
