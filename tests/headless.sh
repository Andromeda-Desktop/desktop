# Sourced: the one way a test starts a headless Andromeda compositor (tests/e2e/lib.sh, the compositor harness and the
# scripts that need their own instance).
# Tests look for search text and titles in the logs, which hide them (protocol/log.h Private).
export ANDROMEDA_LOG_PRIVATE=1
HEADLESS_ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd -P) # canonical: --trust-binary matches /proc/<pid>/exe

# headless_compositor RUNTIME OUTPUTS CONFIG [-uVAR | VAR=VALUE]... [-- WRAPPER...]: execs ${ANDROMEDA} headless with
# RUNTIME as XDG_RUNTIME_DIR, OUTPUTS headless outputs and CONFIG (empty for the installed layered lookup);
# binaries under the repo, /usr/bin and RUNTIME (test
# helpers built there) are trusted. Run it in the background (`headless_compositor ... &`):
# the backgrounded subshell execs, so $! is the compositor (or WRAPPER, which must exec it). The caller redirects its
# output. The compositor runs in its own dev-headless-* user scope unless the caller is already in one (DESKTOP_SCOPED)
# or CI is set. Later VAR=VALUE items override the defaults (WLR_BACKENDS=wayland for a nested run).
headless_compositor() {
  local runtime=$1 outputs=$2 config=$3
  shift 3
  local unset=(-u WAYLAND_DISPLAY -u DISPLAY) assign=() wrapper=() config_arg=()
  [[ -z $config ]] || config_arg=(-c "$config")
  while (($#)); do
    case $1 in
      --) shift; wrapper=("$@"); break ;;
      -u*) unset+=("$1") ;;
      *) assign+=("$1") ;;
    esac
    shift
  done
  # A private state dir: a test compositor never reads or writes the user's saved layouts or shortcut grants.
  exec "$HEADLESS_ROOT/tools/scope.sh" headless env "${unset[@]}" XDG_RUNTIME_DIR="$runtime" XDG_STATE_HOME="$runtime/xdg-state" WLR_BACKENDS=headless \
    WLR_LIBINPUT_NO_DEVICES=1 \
    WLR_HEADLESS_OUTPUTS="$outputs" "${assign[@]}" "${wrapper[@]}" \
    "${ANDROMEDA:?}" "${config_arg[@]}" --trust-binary "$HEADLESS_ROOT/" --trust-binary /usr/bin/ --trust-binary "$runtime/"
}

# The socket PATH accepts connections: between bind and listen its file is there and a connect is refused.
socket_listens() {
  [[ -S $1 ]] && awk -v path="$1" '$4 == "00010000" && $8 == path { found = 1 } END { exit !found }' /proc/net/unix
}

# wait_compositor PID PATH [TIMEOUT_S]: waits until the socket PATH accepts connections. Returns 1 when PID exits first,
# 124 on timeout (default 10 s).
wait_compositor() {
  local pid=$1 path=$2 ticks=$((${3:-10} * 100))
  while ! socket_listens "$path"; do
    kill -0 "$pid" 2> /dev/null || return 1
    ((ticks-- > 0)) || return 124
    sleep 0.01
  done
}
