#include "shell/agents/agent_text.h"

#include "i18n/i18n.h"
#include "shell/live_activity.h"

#include <utility>

namespace agents {

  std::string scopeText(Scope scope) {
    switch (scope) {
    case Scope::Separate:
      return i18n::tr("agents.card.separate");
    case Scope::Windows:
      return i18n::tr("agents.card.windows");
    case Scope::All:
      return i18n::tr("agents.card.all");
    }
    std::unreachable();
  }

  std::string pauseText(State state) {
    return i18n::tr(
        state == State::Taken        ? "agents.card.hand-back"
            : state == State::Paused ? "agents.card.resume"
                                     : "agents.card.pause"
    );
  }

  std::string statusText(const Agent& agent, const std::string& app) {
    std::string text = agent.scope.has_value() ? scopeText(*agent.scope) : std::string();
    if (agent.state == State::Paused) {
      text += " · " + i18n::tr("agents.card.paused");
    } else if (agent.state == State::Taken) {
      text = i18n::tr("agents.card.in-control");
    } else if (!app.empty()) {
      text += " · " + app;
    }
    if (agent.since.has_value()) {
      text += " · " + live_activity::elapsedText(*agent.since);
    }
    return text;
  }

} // namespace agents
