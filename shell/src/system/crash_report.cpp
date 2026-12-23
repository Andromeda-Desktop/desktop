#include "system/crash_report.h"

#include "core/process/process.h"
#include "protocols/xdg_dirs.h"

#include <cstdlib>
#include <string>
#include <system_error>
#include <vector>

namespace crash_report {

  std::filesystem::path directory() {
    return std::filesystem::path(xdg::stateHome()) / "andromeda/crash-reports";
  }

  void save(std::int64_t unixSeconds) {
    // Exit 1 of `debug report` says that it found a failure: the file is there either way.
    (void)process::runAsync(process::shellArgv(
        "f=\"$1/$(date +%Y%m%d-%H%M%S).txt\"; "
        "if [ \"$2\" -gt 0 ]; then set -- --at \"$2\"; else set -- --since 1h; fi; "
        "andromeda debug report \"$@\" --file \"$f\" > /dev/null; [ -s \"$f\" ] && xdg-open \"$f\"",
        {directory().string(), std::to_string(unixSeconds)}
    ));
  }

  void openDirectory() {
    std::error_code ec;
    std::filesystem::create_directories(directory(), ec);
    (void)process::runAsync(std::vector<std::string>{"xdg-open", directory().string()});
  }

} // namespace crash_report
