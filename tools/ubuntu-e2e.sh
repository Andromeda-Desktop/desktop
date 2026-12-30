#!/usr/bin/env bash
# Usage: tools/ubuntu-e2e.sh [ubuntu-version] [e2e-name...]
#        tools/ubuntu-e2e.sh [ubuntu-version] --units [--dry-run [--shards]] [module...]
# The unit suites and the headless E2E scripts in a clean Ubuntu container (default 26.04), on the working tree
# (docs/ubuntu-port.md 4). No names: every script in tests/e2e. --units builds and runs only the unit suites of the
# listed modules (tools/affected.py names); --dry-run prints the selected suites without building, and --shards groups them
# as "shard|module..." lines for CI.
# Build dirs stay in the output dir, so a rerun is incremental. NOCTALIA (a path inside the container, /src = the
# copied tree) overrides the shell binary. UBUNTU_BUILD_LINKER and UBUNTU_BUILD_DEBUG_INFO as in tools/ubuntu-build.sh.
# Output in ~/.cache/andromeda-ubuntu/e2e-<version>/src/: build.log, unit.log, unit-summary.log, e2e-failed.txt, e2e-logs/.
set -euo pipefail

# Canonical unit suite table; module names match tools/affected.py, ledger names match tests/known-failing.tsv.
ALL_UNIT_MODULES=(
  compositor
  shell
  portal
  andromeda-ui
  andromeda-app-kit
  andromeda-preview
  libdesk-markup
  indexer
  apps/files
  apps/terminal
  apps/viewer
  apps/markup
  apps/player
  apps/editor
  apps/time
  apps/store
  apps/notes
  apps/wallpaper
  apps/calculator
  system
)

unit_suite_spec() {
  # module|ledger|kind|dir|build_dir|needs_ghostty|setup_args
  local m=$1
  case $m in
    compositor) echo "$m|compositor|meson|compositor|build-debug|0|--buildtype=debug -Dtests=enabled --force-fallback-for=wlroots-0.20,libliftoff -Dwlroots:libliftoff=enabled -Dlibliftoff:default_library=static -Dlibliftoff:werror=false" ;;
    shell) echo "$m|shell|meson|shell|build-debug|0|--buildtype=debug -Dtests=enabled" ;;
    portal) echo "$m|portal|meson|portal|build-debug|0|--buildtype=debug -Dtests=enabled" ;;
    andromeda-ui) echo "$m|andromeda-ui|meson|andromeda-ui|build-debug|0|--buildtype=debug" ;;
    # It runs the tests of andromeda-services too, which has no build of its own.
    andromeda-app-kit) echo "$m|andromeda-app-kit|meson|andromeda-app-kit|build|0|--buildtype=debug" ;;
    andromeda-preview) echo "$m|andromeda-preview|meson|andromeda-preview|build-debug|0|--buildtype=debug -Dtests=enabled" ;;
    libdesk-markup) echo "$m|libdesk-markup|meson|libdesk-markup|build-debug|0|--buildtype=debug -Dtests=enabled" ;;
    indexer) echo "$m|indexer|meson|indexer|build|0|--buildtype=debug -Dtests=enabled" ;;
    apps/files) echo "$m|files|meson|apps/files|build|1|--buildtype=debugoptimized -Dtests=enabled" ;;
    apps/terminal) echo "$m|terminal|meson|apps/terminal|build|1|--buildtype=debug -Dtests=enabled" ;;
    apps/viewer | apps/markup | apps/player | apps/editor | apps/time | apps/store | apps/notes | apps/wallpaper | apps/calculator)
      echo "$m|${m#apps/}|meson|$m|build|0|--buildtype=debug -Dtests=enabled" ;;
    system) echo "$m|system|cargo|system||0|" ;;
    *) return 1 ;;
  esac
}

select_unit_modules() {
  local m selected=()
  for m in "${ALL_UNIT_MODULES[@]}"; do
    case " $* " in
      *" $m "*) selected+=("$m") ;;
    esac
  done
  ((${#selected[@]} == 0)) || printf '%s\n' "${selected[@]}"
}

unit_shard() {
  case $1 in
    shell) echo shell ;;
    compositor | portal | andromeda-ui | andromeda-app-kit | andromeda-preview | libdesk-markup | indexer) echo core ;;
    apps/*) echo apps ;;
    system) echo system ;;
    *) return 1 ;;
  esac
}

print_unit_shards() {
  local shard m list
  for shard in shell core apps system; do
    list=()
    for m in "$@"; do
      if [[ $(unit_shard "$m") == "$shard" ]]; then list+=("$m"); fi
    done
    ((${#list[@]} == 0)) || printf '%s|%s\n' "$shard" "${list[*]}"
  done
}

VERSION=26.04
units_only=0
dry_run=0
shards_only=0
args=()
seen_pos=0
while (($#)); do
  case $1 in
    --units) units_only=1 ;;
    --dry-run) dry_run=1 ;;
    --shards) shards_only=1 ;;
    --) shift; args+=("$@"); break ;;
    --*) echo "unknown flag: $1" >&2; exit 2 ;;
    *)
      if ((seen_pos == 0)) && [[ $1 == [0-9]* ]]; then
        VERSION=$1
      else
        args+=("$1")
      fi
      seen_pos=1
      ;;
  esac
  shift
done

if ((dry_run && !units_only)); then
  echo "--dry-run requires --units" >&2
  exit 2
fi
if ((shards_only && (!units_only || !dry_run))); then
  echo "--shards requires --units --dry-run" >&2
  exit 2
fi

selected_units=()
if ((units_only)); then
  mapfile -t selected_units < <(select_unit_modules "${args[@]}")
  if ((dry_run)); then
    if ((shards_only)); then
      ((${#selected_units[@]} == 0)) || print_unit_shards "${selected_units[@]}"
    else
      ((${#selected_units[@]} == 0)) || printf '%s\n' "${selected_units[@]}"
    fi
    exit 0
  fi
  if ((${#selected_units[@]} == 0)); then
    echo "no unit suites selected"
    exit 0
  fi
fi

ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT=${XDG_CACHE_HOME:-$HOME/.cache}/andromeda-ubuntu/e2e-$VERSION
IMAGE=andromeda-e2e:ubuntu-$VERSION
cd "$ROOT"

scripts=()
need_ghostty=1
if ((!units_only)); then
  scripts=(tests/e2e/*.sh)
  if ((${#args[@]} > 0)); then
    scripts=("${args[@]%.sh}")
    scripts=("${scripts[@]/%/.sh}")
    scripts=("${scripts[@]/#/tests/e2e/}")
  fi
  # A wrong name fails here, not after the build.
  ls "${scripts[@]}" > /dev/null
  # UBUNTU_E2E_SHARD=2/4 (CI): every fourth script from the second on. Only the first shard runs the unit suites.
  if [[ -n ${UBUNTU_E2E_SHARD:-} ]]; then
    mapfile -t scripts < <(printf '%s\n' "${scripts[@]}" | awk -v s="$UBUNTU_E2E_SHARD" '{ split(s, p, "/"); if (NR % p[2] == p[1] % p[2]) print }')
  fi
  case ${UBUNTU_E2E_SHARD:-1/1} in 1/*) selected_units=(compositor shell) ;; esac
else
  need_ghostty=0
fi

unit_specs=""
for m in "${selected_units[@]}"; do
  spec=$(unit_suite_spec "$m")
  unit_specs+="$spec"$'\n'
  IFS='|' read -r _ _ _ _ _ ng _ <<< "$spec"
  [[ $ng != 1 ]] || need_ghostty=1
done

mkdir -p "$OUT/src"
rm -f "$OUT/src/unit.log" "$OUT/src/unit-summary.log" "$OUT/src"/unit-*.log "$OUT/src/e2e-failed.txt"
git -C "$ROOT" ls-files -co --exclude-standard -z -- . ':(exclude)link' |
  rsync -a --from0 --files-from=- "$ROOT/" "$OUT/src/"

# Kept between runs: compiled objects, Rust crates and libghostty (tools/ci-cache.sh keeps them for CI).
CACHE=$OUT/cache
mkdir -p "$CACHE"/{ccache,cargo,target,helpers} "$OUT/src/system/target"
link_bins=()
for t in "${scripts[@]}"; do
  case ${t##*/} in
    link_clipboard.sh|link_control.sh|link_devices.sh|link_notifications.sh|link_notifications_sync.sh)
      link_bins+=(andromeda-linkd andromeda-link-phone andromeda-link-session) ;;
    link_calls.sh|link_files_shell.sh|link_media.sh|link_phone_page.sh|link_ring.sh|link_share_shell.sh|link_status_shell.sh|lock_call.sh)
      link_bins+=(andromeda-linkd andromeda-link-phone) ;;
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
  link_mount=(-v "$CACHE/link-target:/src/link/target" -e "LINK_BINS=${link_bins[*]}")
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
((need_ghostty == 0)) || take_libghostty "$OUT/src" "$CACHE"
make_image andromeda-e2e "$VERSION" "andromeda-build:ubuntu-$VERSION" << EOF
FROM andromeda-build:ubuntu-$VERSION
RUN apt-get -o Acquire::Retries=5 update && apt-get install -y -qq --no-install-recommends \
  libei-dev libxcb-xtest0-dev dbus dbus-bin libglib2.0-bin grim wtype jq wl-clipboard foot imagemagick ffmpeg ffmpegthumbnailer pipewire pipewire-bin wireplumber \
  pulseaudio-utils gstreamer1.0-tools xdotool mpv flatpak libgl1-mesa-dri mesa-vulkan-drivers fonts-inter fonts-noto-core \
  fonts-noto-color-emoji python3-gi python3-dbus python3-pil gstreamer1.0-plugins-base gstreamer1.0-plugins-good \
  gstreamer1.0-plugins-bad gstreamer1.0-libav gstreamer1.0-pipewire qt6-base-dev qt6-wayland protobuf-compiler libprotobuf-dev libclang-dev xxd sound-theme-freedesktop playerctl zenity qt6-xdgdesktopportal-platformtheme \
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
  -e SCRIPTS="${scripts[*]}" -e UBUNTU_E2E_SHARD -e UNITS_ONLY="$units_only" -e NEED_GHOSTTY="$need_ghostty" -e UNIT_SPECS="$unit_specs" \
  -e PORTAL=/usr/libexec/xdg-desktop-portal "$IMAGE" tools/ubuntu-e2e-session.sh "$(id -u)" "$(id -g)" '
  set -o pipefail
  step() { echo "time: $((SECONDS / 60))m$((SECONDS % 60))s $1"; }
  # A setup that failed halfway leaves a dir without build.ninja; remove it and set up again. Setups mostly wait on one
  # core each, so they run side by side.
  setup() {
    local dir=$1 build=$1/$2
    shift 2
    if [ -f "$build/build.ninja" ]; then
      [ "$UNITS_ONLY" != 1 ] || case " $* " in *" -Dtests=enabled "*) meson configure "$build" -Dtests=enabled ;; esac
    else
      rm -rf "$build" && meson setup "$@" "$build" "$dir"
    fi
  }
  ccache --zero-stats > /dev/null || true
  if [ "$UNITS_ONLY" = 1 ]; then
    {
      [ "$NEED_GHOSTTY" != 1 ] || tools/build-libghostty.sh || exit 10
      setups=()
      while IFS="|" read -r mod _ kind dir build_dir _ setup_args; do
        [ -n "$mod" ] && [ "$kind" = meson ] || continue
        read -ra sargs <<< "$setup_args"
        setup "$dir" "$build_dir" "${sargs[@]}" & setups+=($!)
      done <<< "$UNIT_SPECS"
      for pid in "${setups[@]}"; do wait "$pid" || exit 10; done
      step "set up" >&3
      export CARGO_TARGET_DIR=/helpers
      while IFS="|" read -r mod _ kind dir build_dir _ _; do
        [ -n "$mod" ] && [ "$kind" = meson ] || continue
        ninja -C "$dir/$build_dir" -k0 meson-test-prereq || { echo "FAIL build $mod" >&3; exit 10; }
        step "$mod" >&3
      done <<< "$UNIT_SPECS"
    } 3>&1 > /src/build.log 2>&1 || exit 10
  else
    # Only the first shard runs the unit suites: they do not depend on the scripts.
    case ${UBUNTU_E2E_SHARD:-1/1} in 1/*) shell_tests=enabled ;; *) shell_tests=disabled ;; esac
    # An app builds its tests only for a script that starts one of them.
    tests_for() { case " $SCRIPTS " in *"/$1.sh "*) echo auto ;; *) echo disabled ;; esac; }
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
  fi
  if [ -n "$UNIT_SPECS" ]; then
    : > /src/unit.log
    : > /src/unit-summary.log
    while IFS="|" read -r mod ledger kind dir build_dir _ _; do
      [ -n "$mod" ] || continue
      logbase="unit-${ledger}"
      rc=0
      if [ "$kind" = cargo ]; then
        # Unset CARGO_TARGET_DIR so system uses its cached /src/system/target dir.
        (cd "$dir" && env -u CARGO_TARGET_DIR PATH=/usr/lib/rust-1.97/bin:$PATH cargo test --color never --no-fail-fast) > "/src/$logbase.log" 2>&1 || rc=$?
        cat "/src/$logbase.log" >> /src/unit.log
        tools/quiet.sh report-cargo "$ledger" "/src/$logbase.log" "$rc" "$dir" >> /src/unit-summary.log 2>&1 || unit=1
      else
        build="$dir/$build_dir"
        meson test -C "$build" --no-rebuild --print-errorlogs --logbase "$logbase" > "/src/$logbase.log" 2>&1 || rc=$?
        cat "/src/$logbase.log" >> /src/unit.log
        tools/quiet.sh report-meson "$ledger" "$build/meson-logs/$logbase.json" "/src/$logbase.log" "$rc" "$build" >> /src/unit-summary.log 2>&1 || unit=1
      fi
    done <<< "$UNIT_SPECS"
    step "unit suites"
    cat /src/unit-summary.log
  fi
  if [ "$UNITS_ONLY" = 1 ]; then
    [ -z "${unit:-}" ] || exit 11
    exit 0
  fi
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
      0) echo "pass $n"; grep "^MEASURED" "$d/$n.log" || true
        # What moves is no picture: a clip of it is kept.
        find artifacts -name clip.mp4 -newer "$d/started" -exec cp {} "$d/$n.mp4" \; ;;
      77) echo "skip $n"; grep -m 1 "^SKIP:" "$d/$n.log" || true ;;
      *) echo "FAIL $n"; why "$n"; echo "$n" >> /src/e2e-failed.txt
        mkdir -p "/src/e2e-logs/$n"
        find artifacts -name "*.png" -newer "$d/started" -exec cp {} "/src/e2e-logs/$n/" \; ;;
    esac
  done
  step scripts
  mkdir -p /src/e2e-logs && cp "$d"/*.log "$d"/*.mp4 /src/e2e-logs/ 2> /dev/null
  [ -z "${unit:-}" ] || exit 11
  [ ! -s /src/e2e-failed.txt ] || exit 12
' || status=$?
echo "ccache:"
docker run --rm --user "$(id -u):$(id -g)" -v "$CACHE/ccache:/ccache" -e CCACHE_DIR=/ccache "$IMAGE" ccache --show-stats --verbose || true
ccache_misses "$IMAGE" "$CACHE/ccache" > "$OUT/ccache-misses"
((need_ghostty == 0)) || keep_libghostty "$OUT/src" "$CACHE"
# What failed and its last words, so the job log on GitHub answers without the artifact.
if [[ $status == 1[12] && -s $OUT/src/e2e-failed.txt ]]; then
  while read -r name; do
    echo "--- $name"
    tail -n 15 "$OUT/src/e2e-logs/$name.log" || true
    # A script that starts the shell keeps its log in artifacts/<name with dashes>/.
    grep -aE "launcher|panel|WRN|ERR" "$OUT/src/artifacts/${name//_/-}/noctalia.log" 2> /dev/null | tail -n 40 | cut -c 1-300 || true
  done < "$OUT/src/e2e-failed.txt"
fi
case $status in
  0) if ((units_only)); then echo "PASS: unit suites"; else echo "PASS: unit suites and E2E"; fi ;;
  10) grep -aE -A4 "error:|undefined reference|ERROR:|^FAILED" "$OUT/src/build.log" | cut -c 1-300 | head -n 120 || true
    echo "FAIL build: $(tail -n 3 "$OUT/src/build.log")" ;;
  11) if ((units_only)); then
      echo "FAIL unit suites: $OUT/src/unit.log"
    else
      echo "FAIL unit suites: $OUT/src/unit.log; E2E failures: $(tr '\n' ' ' < "$OUT/src/e2e-failed.txt")"
    fi ;;
  12) echo "FAIL E2E: $(tr '\n' ' ' < "$OUT/src/e2e-failed.txt") (logs: $OUT/src/e2e-logs/)" ;;
  *) echo "FAIL: container exit $status" ;;
esac
exit "$status"
