#!/usr/bin/env bash
# Usage (root, in the container of tools/ubuntu-e2e.sh): tools/ubuntu-e2e-session.sh UID GID COMMAND
# Runs COMMAND as that user with a session bus and a systemd user manager, as on a real login: scripts put programs into
# transient scopes, and the compositor and Activity read their cgroups. The container has no systemd as its first process,
# so this hands the user a cgroup subtree by hand. Without a writable cgroup tree the command runs without a manager.
set -euo pipefail
uid=$1 gid=$2 command=$3
groups=$(id -G | tr ' ' '\n' | grep -vx 0 | paste -sd,) || true
runtime=/run/user/$uid
as_user=(setpriv --reuid "$uid" --regid "$gid")
[[ -n $groups ]] && as_user+=(--groups "$groups") || as_user+=(--clear-groups)
mkdir -p "$runtime"
chown "$uid:$gid" "$runtime"
chmod 700 "$runtime"

cg=/sys/fs/cgroup
own_cgroup() {
  mount -o remount,rw "$cg" && mkdir -p "$cg/init" "$cg/user/session" || return
  # A cgroup with processes of its own cannot hand controllers to its children.
  for pid in $(< "$cg/cgroup.procs"); do echo "$pid" > "$cg/init/cgroup.procs" 2> /dev/null || true; done
  for controller in $(< "$cg/cgroup.controllers"); do
    echo "+$controller" > "$cg/cgroup.subtree_control" 2> /dev/null &&
      echo "+$controller" > "$cg/user/cgroup.subtree_control" 2> /dev/null || true
  done
  chown -R "$uid:$gid" "$cg/user"
  echo $$ > "$cg/user/session/cgroup.procs"
}
if own_cgroup; then
  # systemd takes a machine without this folder for one that another init booted, and its user manager refuses to run.
  mkdir -p /run/systemd/system
  export XDG_RUNTIME_DIR=$runtime DBUS_SESSION_BUS_ADDRESS=unix:path=$runtime/bus
  "${as_user[@]}" dbus-daemon --session --address="$DBUS_SESSION_BUS_ADDRESS" --nofork --nopidfile > "$runtime/bus.log" 2>&1 &
  for _ in {1..50}; do [[ -S $runtime/bus ]] && break; sleep 0.1; done
  "${as_user[@]}" /usr/lib/systemd/systemd --user --log-target=console > "$runtime/manager.log" 2>&1 &
  for _ in {1..100}; do "${as_user[@]}" systemctl --user show-environment > /dev/null 2>&1 && break; sleep 0.1; done
  echo "user manager: $("${as_user[@]}" systemctl --user is-system-running 2>&1 || true)"
else
  echo "user manager: none, the cgroup tree is read-only"
fi
rc=0
"${as_user[@]}" bash -c "$command" || rc=$?
exit "$rc"
