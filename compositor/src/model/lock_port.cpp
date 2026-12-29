#include "model/lock_port.h"

namespace andromeda {

  namespace {
    class NoLock final : public LockPort {
    public:
      void handleOutputCommit(Output& /*output*/, uint32_t /*commitSeq*/) override {}
      void handleOutputPresent(Output& /*output*/, uint32_t /*commitSeq*/, bool /*presented*/) override {}
      void handleOutputStateChanged(Output& /*output*/) override {}
      [[nodiscard]] int pollBackdrops(const Output& /*output*/) override { return 0; }
    };
  } // namespace

  LockPort& noLock() {
    static NoLock port;
    return port;
  }

} // namespace andromeda
