#include "app/modules/hooks_module.h"

#include "config/config_types.h"
#include "core/process/process.h"
#include "util/file_utils.h"

#include <chrono>
#include <string>
#include <utility>
#include <vector>

HooksModule::HooksModule(Hooks hooks) : m_hooks(std::move(hooks)) {}

bool HooksModule::reads(const ConfigChangeSet& change) const { return change.changed<HooksConfig>(); }

void HooksModule::start(const Config& config) {
  m_service.setCommandRunner(m_hooks.run);
  m_service.setBlockingCommandRunner(m_hooks.runBlocking);
  m_service.setUnitRunner(
      [](std::vector<std::string> argv, std::function<void(bool)> done) {
        process::RunOptions options;
        options.maxOutputBytes = 4 * 1024;
        // RuntimeMaxSec stops the unit; this stops a systemd-run that never returns.
        options.timeout = HookManager::kTimeout + std::chrono::seconds(5);
        process::RunCallbacks callbacks{.onExit = [done](process::RunResult result) { done(static_cast<bool>(result)); }};
        if (!process::runAsync(std::move(argv), std::move(callbacks), std::move(options))) {
          done(false);
        }
      },
      FileUtils::expandXdgBaseDir("$XDG_CONFIG_HOME/andromeda/hooks")
  );
  m_service.setAsyncCommandRunner(HookManager::shellCommandRunner());
  m_service.reload(hooksSettings(config));
}

void HooksModule::reload(const Config& config) { m_service.reload(hooksSettings(config)); }
