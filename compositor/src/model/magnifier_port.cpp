#include "model/magnifier_port.h"

namespace andromeda {

  namespace {
    class NoMagnifier final : public MagnifierPort {
    public:
      void outputsChanged() override {}
      void settle(const Output& /*output*/) override {}
    };
  } // namespace

  MagnifierPort& noMagnifier() {
    static NoMagnifier port;
    return port;
  }

} // namespace andromeda
