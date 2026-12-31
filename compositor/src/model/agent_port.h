#pragma once

#include <cstdint>

struct wlr_surface;

namespace andromeda {

  // What windows ask about an agent that works in them. AgentFocus implements it.
  class AgentPort {
  public:
    AgentPort(const AgentPort&) = delete;
    AgentPort& operator=(const AgentPort&) = delete;

    // Whether the agent works in the window of `surface`: what that opens takes no focus.
    [[nodiscard]] virtual bool drives(const wlr_surface* surface) const = 0;
    // Whether `serial` belongs to input the agent sent: it activates and raises nothing for the user.
    [[nodiscard]] virtual bool sent(uint32_t serial) const = 0;

  protected:
    AgentPort() = default;
    ~AgentPort() = default;
  };

  // Stands in where no agent can work: none drives a window and no serial is its own.
  [[nodiscard]] AgentPort& noAgent();

} // namespace andromeda
