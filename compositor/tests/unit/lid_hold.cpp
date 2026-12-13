#include "output/lid_hold.h"

#include "check.h"

#include <array>
#include <vector>

using andromeda::LidHoldAction;
using andromeda::lidHoldAction;
using andromeda::LidHoldOutput;
using andromeda::lidHolds;

namespace {

  // Applies each output's action until none is left, as the server's reconcile does after every commit.
  std::vector<LidHoldOutput> settle(std::vector<LidHoldOutput> outputs, bool lidClosed) {
    for (int round = 0; round < 8; ++round) {
      bool changed = false;
      for (size_t i = 0; i < outputs.size(); ++i) {
        switch (lidHoldAction(outputs, i, lidClosed)) {
        case LidHoldAction::None:
          break;
        case LidHoldAction::Disable:
          outputs[i].desktopEnabled = false;
          changed = true;
          break;
        case LidHoldAction::Enable:
          outputs[i].desktopEnabled = true;
          changed = true;
          break;
        }
      }
      if (!changed) {
        return outputs;
      }
    }
    return {};
  }

} // namespace

// Every combination of one panel and one external display, both lid states, from every starting state: the settled
// panel is on exactly when its policy wants it and the lid does not hold it, and the external is never touched.
ANDROMEDA_TEST(lidHoldSettlesEveryPanelAndExternalCombination) {
  for (int bits = 0; bits < (1 << 7); ++bits) {
    const bool lidClosed = (bits & 1) != 0;
    const LidHoldOutput panel{
        .builtIn = true,
        .desktopEnabled = (bits & 2) != 0,
        .policyEnabled = (bits & 4) != 0,
        .disableOnLid = (bits & 8) != 0,
    };
    const LidHoldOutput external{
        .builtIn = false,
        .desktopEnabled = (bits & 16) != 0,
        .policyEnabled = (bits & 32) != 0,
        .disableOnLid = (bits & 64) != 0,
    };
    const std::vector<LidHoldOutput> settled = settle({panel, external}, lidClosed);
    CHECK_EQ(settled.size(), size_t{2});
    if (settled.size() != 2) {
      continue;
    }
    const bool held = lidClosed && panel.disableOnLid && external.desktopEnabled;
    CHECK_EQ(settled[0].desktopEnabled, panel.policyEnabled && !held);
    CHECK_EQ(settled[1].desktopEnabled, external.desktopEnabled);
  }
}

ANDROMEDA_TEST(closedLidWithOnlyThePanelKeepsItOn) {
  const std::array outputs{
      LidHoldOutput{.builtIn = true, .desktopEnabled = true, .policyEnabled = true, .disableOnLid = true}
  };
  CHECK(!lidHolds(outputs, 0, true));
  CHECK_EQ(lidHoldAction(outputs, 0, true), LidHoldAction::None);
}

// A mirror of the panel is not on the desktop, so it does not hold the panel off.
ANDROMEDA_TEST(aMirrorDoesNotHoldThePanel) {
  const std::array outputs{
      LidHoldOutput{.builtIn = true, .desktopEnabled = true, .policyEnabled = true, .disableOnLid = true},
      LidHoldOutput{.builtIn = false, .desktopEnabled = false, .policyEnabled = false},
  };
  CHECK(!lidHolds(outputs, 0, true));
}

// A panel that mirrors the external display is not on the desktop, so the lid does not hold it.
ANDROMEDA_TEST(aMirroringPanelIsNotHeld) {
  const std::array outputs{
      LidHoldOutput{.builtIn = true, .mirroring = true, .disableOnLid = true},
      LidHoldOutput{.builtIn = false, .desktopEnabled = true, .policyEnabled = true},
  };
  CHECK(!lidHolds(outputs, 0, true));
}

// Two built-in panels never hold each other off.
ANDROMEDA_TEST(aSecondPanelDoesNotHoldTheFirst) {
  const std::array outputs{
      LidHoldOutput{.builtIn = true, .desktopEnabled = true, .policyEnabled = true, .disableOnLid = true},
      LidHoldOutput{.builtIn = true, .desktopEnabled = true, .policyEnabled = true, .disableOnLid = true},
  };
  CHECK(!lidHolds(outputs, 0, true));
  CHECK(!lidHolds(outputs, 1, true));
}

int main() { return RUN_TESTS(); }
