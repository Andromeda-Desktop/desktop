#pragma once

#include "settings/keybind_parse.h"

#include <array>
#include <cstdint>
#include <optional>

namespace andromeda {

  // What a three- or four-finger touchpad gesture does.
  enum class GestureUse : uint8_t {
    Auto,       // the built-in use of that gesture
    Workspaces, // switches workspaces, following the fingers
    Windows,    // scrolls the strip of windows, or steps through the window switcher where there is none
    Overview,   // opens and closes the overview, following the fingers
    Actions,    // runs an action for each way
    None,       // nothing; with nothing on the other axis either, applications get the gesture
  };

  struct HotCornerSettings {
    bool enabled = false;
    int delayMs = 500;
    std::optional<Keybind> action;
    bool operator==(const HotCornerSettings&) const = default;
  };

  struct HotCornersSettings {
    // Corners are ordered top-left, top-right, bottom-left, bottom-right.
    std::array<HotCornerSettings, 4> corners;
    bool operator==(const HotCornersSettings&) const = default;
  };

  struct GestureSettings {
    GestureUse use = GestureUse::Auto;
    // For GestureUse::Actions: left and right, up and down, or in and out.
    std::array<std::optional<Keybind>, 2> actions;
    // Run the action again for each further step the fingers go.
    bool repeat = false;
    bool operator==(const GestureSettings&) const = default;
  };

  // Touchpad gestures of three and four fingers.
  struct GesturesSettings {
    GestureSettings threeHorizontal;
    GestureSettings threeVertical;
    GestureSettings fourHorizontal;
    GestureSettings fourVertical;
    GestureSettings fourPinch;
    bool operator==(const GesturesSettings&) const = default;
  };

  // The gesture settings of the running config. Call it at use: a reload replaces the object.
  [[nodiscard]] const GesturesSettings& gesturesSettings();
  // The hot corner settings of the running config. Call it at use: a reload replaces the object.
  [[nodiscard]] const HotCornersSettings& hotCornersSettings();

} // namespace andromeda
