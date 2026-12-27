#pragma once

#include "session/session_settings.h"

#include <vector>

namespace lockscreen {

  [[nodiscard]] std::vector<SessionAction> resolveSessionActions(
      const std::vector<SessionAction>& configured, const std::vector<SessionAction>& defaults
  );

} // namespace lockscreen
