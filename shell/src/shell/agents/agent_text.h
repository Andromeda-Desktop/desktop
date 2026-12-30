#pragma once

#include "agents/agent_list.h"

#include <string>

namespace agents {

  [[nodiscard]] std::string scopeText(Scope scope);
  // "Own desktop · Firefox · 4:12"; a paused agent says so in place of the app. `app` names the app it last used.
  [[nodiscard]] std::string statusText(const Agent& agent, const std::string& app);

} // namespace agents
