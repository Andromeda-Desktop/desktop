#pragma once

#include <cstdint>
#include <filesystem>

namespace crash_report {

  // Where saved crash reports go: $XDG_STATE_HOME/andromeda/crash-reports.
  [[nodiscard]] std::filesystem::path directory();

  // Writes one text file with everything about the problem at `unixSeconds` (`andromeda debug report`: versions, crash and
  // freeze reports, the log lines around it, after a reboot too) and opens it. 0: the last hour. Nothing is sent anywhere.
  void save(std::int64_t unixSeconds);

  // Opens the report folder in the file manager.
  void openDirectory();

} // namespace crash_report
