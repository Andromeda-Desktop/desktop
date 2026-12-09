#include "system/open_terminal_here.h"

#include "core/log.h"
#include "core/process/process.h"

namespace {
  constexpr Logger kLog("terminal");
  constexpr const char* kTerminal = "andromeda-terminal";
} // namespace

bool openTerminalIn(const std::filesystem::path& dir, const std::string& activationToken) {
  if (!process::commandExists(kTerminal)) {
    kLog.warn("{} is not on PATH", kTerminal);
    return false;
  }
  // The folder goes as an argument: a launch forwarded to the running instance keeps no working directory.
  if (!process::runAsync({kTerminal, dir.string()}, activationToken, dir.string())) {
    kLog.warn("{} did not start in {}", kTerminal, dir.string());
    return false;
  }
  kLog.info("terminal in {}", dir.string());
  return true;
}
