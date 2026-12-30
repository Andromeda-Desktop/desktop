#include "provider/agent_marks.h"

#include "provider/provider.h"
#include "server/dsk_surface.h"
#include "server/server.h"
#include "view/view.h"

#include <algorithm>
#include <optional>
#include <utility>

namespace andromeda {

  std::vector<idl::Id> AgentMarks::set(std::vector<idl::AgentWindows> agents) {
    if (m_agents.empty() && agents.empty()) {
      return {};
    }
    m_agents = std::move(agents);
    return apply();
  }

  void AgentMarks::sync() {
    if (!m_agents.empty()) {
      (void)apply();
    }
  }

  std::vector<idl::Id> AgentMarks::apply() {
    std::vector<idl::Id> marked;
    const DskSurfaceManager* dsk = m_context.server().dskSurfaces();
    for (const auto& view : m_context.server().views()) {
      std::optional<AgentMark::Look> look;
      // No agent sees into a secure window, whatever the list says.
      if (view->mapped()
          && view->extForeignIdentifier() != nullptr
          && (dsk == nullptr || !dsk->secureTree(view->rootSurface()))) {
        const idl::Id id = m_context.windowEntry(*view).id;
        for (const idl::AgentWindows& agent : m_agents) {
          const bool works = agent.at == id;
          // One mark a window: the agent at work in it, else the first that may use it.
          if (std::ranges::contains(agent.windows, id) && (!look || (works && !look->works))) {
            look = AgentMark::Look{.agent = agent.agent, .name = agent.name, .works = works};
          }
        }
        if (look) {
          marked.push_back(id);
        }
      }
      view->setAgentMark(look);
    }
    return marked;
  }

} // namespace andromeda
