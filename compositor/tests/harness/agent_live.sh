# Sourced by the agent_live_* checks: runs one scenario of agent_live.py.

agent_live() {
  local broker=${ANDROMEDA_AGENTD:-$ANDROMEDA_REPO/../system/target/debug/andromeda-agent-broker}
  if [[ ! -x $broker ]]; then
    echo "SKIP: needs andromeda-agent-broker (cargo build -p andromeda-agentd, or ANDROMEDA_AGENTD)"
    return 0
  fi
  local version
  for version in 3.0 4.0; do
    if ! python3 -c "import gi; gi.require_version('Gtk', '$version')" 2> /dev/null; then
      echo "SKIP: needs GTK $version for Python"
      return 0
    fi
  done
  if ! command -v wl-copy > /dev/null; then
    echo "SKIP: needs wl-clipboard"
    return 0
  fi
  printf '\n[animation]\nenabled = false\n' >> "$ANDROMEDA_CONFIG"
  "$ANDROMEDA" msg config-reload > /dev/null
  python3 "$ANDROMEDA_REPO/tests/harness/agent_live.py" "$broker" "$ANDROMEDA_RUNTIME_DIR" "$1"
}
