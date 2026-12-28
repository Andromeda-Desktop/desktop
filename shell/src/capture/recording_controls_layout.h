#pragma once

#include "compositors/screencopy_capture.h"

#include <chrono>
#include <optional>
#include <string>

// Where the controls of a recording stand on a screen, and what they show. Pure, so that "never in the video" is
// tested.
namespace recording {

  struct ControlsRoom {
    LogicalRect screen;
    // What is recorded on it; the controls are centred under it. The whole screen when nothing of it is.
    LogicalRect recorded;
    // The controls would be in the video over `recorded`: an area or a screen is recorded, and the compositor cannot
    // leave surfaces out.
    bool avoid = true;
    int width = 0;
    int height = 0;
    // Between the controls and what is recorded or the end of the screen.
    int gap = 0;
  };

  // Under what is recorded, else over it, else beside it. Nothing when it leaves no room and must be avoided.
  [[nodiscard]] std::optional<LogicalRect> placeControls(const ControlsRoom& room);

  // The line around an area stands this far outside it, so that no pixel of it is recorded at any scale.
  [[nodiscard]] LogicalRect grow(const LogicalRect& rect, int by);

  // 0:42, 12:05 or 1:02:03.
  [[nodiscard]] std::string clockText(std::chrono::nanoseconds length);

} // namespace recording
