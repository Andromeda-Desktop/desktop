#pragma once

#include "model/overview_port.h"

#include <cstdint>

namespace andromeda {

  enum class KeybindAction;

  // What the parts below Overview ask of it.
  class OverviewPart : public OverviewPort {
  public:
    virtual void onFocusChanged() = 0;
    // Configured actions retain their regular handlers throughout the closing animation.
    virtual bool handleKeybindAction(KeybindAction action) = 0;

  protected:
    OverviewPart() = default;
    ~OverviewPart() = default;
  };

} // namespace andromeda
