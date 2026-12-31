#pragma once

#include "model/agent_port.h"

struct wlr_data_source;

namespace andromeda {

  // What the parts below AgentFocus ask of it.
  class AgentPart : public AgentPort {
  public:
    // The client the agent is in asks to own the clipboard. Takes ownership; null empties it.
    virtual void copied(wlr_data_source* source) = 0;
    // An X11 window has the agent's keyboard, so X11 has its focus there too.
    [[nodiscard]] virtual bool typesInX11() const = 0;

  protected:
    AgentPart() = default;
    ~AgentPart() = default;
  };

} // namespace andromeda
