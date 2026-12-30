#include "model/still_port.h"

#include "wlr.h"

namespace andromeda {

  void WlrBufferUnlock::operator()(wlr_buffer* buffer) const { wlr_buffer_unlock(buffer); }

  namespace {
    class NoStill final : public StillPort {
    public:
      [[nodiscard]] std::unique_ptr<StillTake> prepare(Output& /*output*/) override { return nullptr; }
      void taken(Output& /*output*/, std::unique_ptr<StillTake> /*take*/) override {}
      void captureFailed(const Output& /*output*/) override {}
      void screenIdle() override {}
      void outputsChanged() override {}
    };
  } // namespace

  StillPort& noStill() {
    static NoStill port;
    return port;
  }

} // namespace andromeda
