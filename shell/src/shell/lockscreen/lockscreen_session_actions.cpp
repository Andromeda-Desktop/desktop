#include "shell/lockscreen/lockscreen_session_actions.h"

#include "shell/session/session_action_meta.h"
#include "util/string_utils.h"

#include <algorithm>

namespace {

  [[nodiscard]] bool hasEnabledSuspend(const std::vector<SessionAction>& actions) {
    return std::ranges::any_of(actions, [](const SessionAction& row) {
      return row.enabled && row.action == "suspend";
    });
  }

  [[nodiscard]] std::vector<SessionAction>
  filterActions(const std::vector<SessionAction>& actions) {
    const bool explicitSuspend = hasEnabledSuspend(actions);
    std::vector<SessionAction> out;
    out.reserve(actions.size());

    for (const auto& row : actions) {
      if (!row.enabled || !session_action::isKnown(row.action) || row.action == "lock"
          || row.action == "lock_down") {
        continue;
      }
      // A custom command runs anything as the user: a bystander at the lock screen gets no such button.
      if (row.action == "command") {
        continue;
      }
      if (row.action == "lock_and_suspend"
          && (explicitSuspend || (row.command.has_value() && !StringUtils::trim(*row.command).empty()))) {
        continue;
      }
      out.push_back(row);
    }
    return out;
  }

} // namespace

std::vector<SessionAction> lockscreen::resolveSessionActions(
    const std::vector<SessionAction>& configured, const std::vector<SessionAction>& defaults
) {
  auto resolved = filterActions(configured);
  if (resolved.empty()) {
    resolved = filterActions(defaults);
  }
  return resolved;
}
