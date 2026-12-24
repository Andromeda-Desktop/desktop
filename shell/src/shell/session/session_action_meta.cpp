#include "shell/session/session_action_meta.h"

#include <string_view>

namespace session_action {

  namespace {

    [[nodiscard]] bool isBuiltinAction(std::string_view action) {
      return action == "lock"
          || action == "lock_down"
          || action == "logout"
          || action == "suspend"
          || action == "lock_and_suspend"
          || action == "reboot"
          || action == "reboot_uefi"
          || action == "shutdown"
          || action == "hibernate"
          || action == "suspend_then_hibernate";
    }

  } // namespace

  bool isKnown(std::string_view action) { return isBuiltinAction(action) || action == "command"; }

  const char* labelKey(std::string_view action) {
    if (action == "lock") {
      return "session.actions.lock";
    }
    if (action == "lock_down") {
      return "session.actions.lock-down";
    }
    if (action == "logout") {
      return "session.actions.logout";
    }
    if (action == "suspend") {
      return "session.actions.suspend";
    }
    if (action == "lock_and_suspend") {
      return "session.actions.lock-and-suspend";
    }
    if (action == "reboot") {
      return "session.actions.reboot";
    }
    if (action == "reboot_uefi") {
      return "session.actions.reboot-uefi";
    }
    if (action == "shutdown") {
      return "session.actions.shutdown";
    }
    if (action == "hibernate") {
      return "session.actions.hibernate";
    }
    if (action == "suspend_then_hibernate") {
      return "session.actions.suspend-then-hibernate";
    }
    return "session.actions.custom";
  }

  const char* defaultGlyph(std::string_view action) {
    if (action == "lock" || action == "lock_down") {
      return "lock";
    }
    if (action == "logout") {
      return "logout";
    }
    if (action == "suspend") {
      return "suspend";
    }
    if (action == "lock_and_suspend") {
      return "suspend";
    }
    if (action == "reboot") {
      return "reboot";
    }
    if (action == "reboot_uefi") {
      return "reboot-uefi";
    }
    if (action == "shutdown") {
      return "shutdown";
    }
    if (action == "hibernate") {
      return "hibernate";
    }
    if (action == "suspend_then_hibernate") {
      return "suspend";
    }
    return "terminal";
  }

  std::optional<std::string_view> canonicalActionName(std::string_view ipcOrConfigAction) {
    if (ipcOrConfigAction == "lock-down") {
      return std::string_view{"lock_down"};
    }
    if (ipcOrConfigAction == "lock-and-suspend") {
      return std::string_view{"lock_and_suspend"};
    }
    if (ipcOrConfigAction == "suspend-then-hibernate") {
      return std::string_view{"suspend_then_hibernate"};
    }
    if (ipcOrConfigAction == "reboot-uefi") {
      return std::string_view{"reboot_uefi"};
    }
    if (isBuiltinAction(ipcOrConfigAction)) {
      return ipcOrConfigAction;
    }
    return std::nullopt;
  }

} // namespace session_action
