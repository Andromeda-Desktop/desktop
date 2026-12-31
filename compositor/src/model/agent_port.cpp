#include "model/agent_port.h"

namespace andromeda {

  namespace {
    class NoAgent final : public AgentPort {
    public:
      [[nodiscard]] bool drives(const wlr_surface* /*surface*/) const override { return false; }
      [[nodiscard]] bool sent(uint32_t /*serial*/) const override { return false; }
    };
  } // namespace

  AgentPort& noAgent() {
    static NoAgent port;
    return port;
  }

} // namespace andromeda
