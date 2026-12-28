#include "debug/debug_ipc.h"

#include "cli/schema_msg.h"
#include "core/log.h"
#include "ipc/ipc_arg_parse.h"
#include "ipc/ipc_service.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace {
  constexpr Logger kLog("app");
  constexpr IpcService::HandlerOptions kHidden{.actionEditorVisibility = IpcService::ActionEditorVisibility::Hidden};
} // namespace

void registerDebugIpc(IpcService& ipc) {
  ipc.bind(
      noctalia::cli::msg::logLevelSet,
      [](const std::string& args) -> std::string {
        const auto parts = noctalia::ipc::splitWords(args);
        if (parts.size() != 1) {
          return "error: log-level-set requires <debug|info|warn|error>\n";
        }
        const auto level = parseLogLevel(parts[0]);
        if (!level.has_value()) {
          return "error: invalid log level (use debug, info, warn, or error)\n";
        }
        setLogLevel(*level);
        kLog.info("log level set to {}", logLevelName(*level));
        return "ok\n";
      },
      kHidden
  );
  ipc.bind(
      noctalia::cli::msg::logLevelStatus,
      [](const std::string&) -> std::string { return std::string(logLevelName(currentLogLevel())) + "\n"; }, kHidden
  );
  ipc.bind(
      noctalia::cli::msg::debugThreads,
      [](const std::string&) -> std::string {
        std::vector<std::string> names;
        std::error_code ec;
        for (const auto& entry : std::filesystem::directory_iterator("/proc/self/task", ec)) {
          std::ifstream comm(entry.path() / "comm");
          std::string name;
          if (std::getline(comm, name) && name.starts_with("dsk-")) {
            names.push_back(std::move(name));
          }
        }
        std::ranges::sort(names);
        std::string out = std::to_string(names.size()) + "\n";
        for (const auto& name : names) {
          out += name + "\n";
        }
        return out;
      },
      kHidden
  );
}
