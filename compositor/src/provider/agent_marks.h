#pragma once

#include "compositor_actions.h"

#include <vector>

namespace andromeda {

  class ProviderPort;

  // Which windows show an AgentMark: the agent service's last list, applied to the windows that are open. The service
  // decides it; the list ends with its connection.
  class AgentMarks {
  public:
    explicit AgentMarks(ProviderPort& context) : m_context(context) {}

    // Returns the windows that are marked now.
    std::vector<idl::Id> set(std::vector<idl::AgentWindows> agents);
    // A window opened, closed or turned secure.
    void sync();
    void clear() { (void)set({}); }

  private:
    std::vector<idl::Id> apply();

    ProviderPort& m_context;
    std::vector<idl::AgentWindows> m_agents;
  };

} // namespace andromeda
