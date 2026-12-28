#include "shell/session/session_ipc.h"

#include "config/config_service.h"
#include "config/config_types.h"
#include "ipc/ipc_arg_parse.h"
#include "ipc/ipc_service.h"
#include "lockscreen/lockscreen_settings.h"
#include "session/session_settings.h"
#include "session/session_action_meta.h"
#include "shell/session/session_action_runner.h"

#include <string>
#include <string_view>

namespace {

  [[nodiscard]] SessionAction builtinAction(std::string_view action) {
    return SessionAction{.action = std::string(action)};
  }

  [[nodiscard]] std::string unknownSessionActionError(std::string_view action) {
    return "error: unknown session action \""
        + std::string(action)
        + "\" (try: lock, lock-down, suspend, lock-and-suspend, logout, reboot, reboot-uefi, shutdown, hibernate, "
          "suspend-then-hibernate)\n";
  }

} // namespace

void registerSessionIpc(IpcService& ipc, SessionActionRunner& runner, ConfigService& config) {
  const auto dispatch = [&runner, &config](const std::string& args) -> std::string {
    const auto parts = noctalia::ipc::splitWords(args);
    if (parts.empty()) {
      return "error: session requires "
             "<lock|lock-down|suspend|lock-and-suspend|logout|reboot|reboot-uefi|shutdown|hibernate|suspend-then-hibernate>\n";
    }

    const std::string& ipcAction = parts[0];
    const auto action = session_action::canonicalActionName(ipcAction);
    if (!action.has_value()) {
      return unknownSessionActionError(ipcAction);
    }

    if (*action == "lock" || *action == "lock_down") {
      if (!isLockScreenEnabled(config.config())) {
        return "error: lock screen disabled\n";
      }
      if (*action == "lock_down" ? runner.sessionLock().lockDown() : runner.sessionLock().lock()) {
        return "ok\n";
      }
      return "error: lock screen unavailable\n";
    }
    if (*action == "lock_and_suspend") {
      if (!isLockScreenEnabled(config.config())) {
        runner.invoke(builtinAction("suspend"));
        return "ok\n";
      }
      runner.invoke(builtinAction(*action));
      return "ok\n";
    }

    runner.invoke(builtinAction(*action));
    return "ok\n";
  };

  ipc.bind(noctalia::cli::msg::session, dispatch);
}
