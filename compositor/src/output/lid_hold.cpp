#include "output/lid_hold.h"

namespace andromeda {

  bool lidHolds(std::span<const LidHoldOutput> outputs, size_t index, bool lidClosed) {
    const LidHoldOutput& panel = outputs[index];
    if (!lidClosed || !panel.builtIn || !panel.disableOnLid || panel.mirroring) {
      return false;
    }
    for (size_t other = 0; other < outputs.size(); ++other) {
      if (other != index && !outputs[other].builtIn && outputs[other].desktopEnabled) {
        return true;
      }
    }
    return false;
  }

  LidHoldAction lidHoldAction(std::span<const LidHoldOutput> outputs, size_t index, bool lidClosed) {
    const LidHoldOutput& output = outputs[index];
    if (!output.builtIn) {
      return LidHoldAction::None;
    }
    const bool wanted = output.policyEnabled && !lidHolds(outputs, index, lidClosed);
    if (wanted == output.desktopEnabled) {
      return LidHoldAction::None;
    }
    return wanted ? LidHoldAction::Enable : LidHoldAction::Disable;
  }

} // namespace andromeda
