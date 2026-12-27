#pragma once

namespace andromeda::config {

  // Entry point for `andromeda-shell config <command> [options]`. Returns a process
  // exit code. Pure CLI helper; does not start Application or mutate live config.
  int runCli(int argc, char* argv[]);

} // namespace andromeda::config
