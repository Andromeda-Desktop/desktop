#pragma once

#include "ui/palette.h"

#include <functional>
#include <optional>
#include <string>

class Image;
class Renderer;

namespace shell::dock {

  // The hands over the Time app's icon. The nodes belong to the face image.
  struct ClockHands {
    Image* hour = nullptr;
    Image* minute = nullptr;
  };

  // The face without hands to draw in place of `iconPath`, or "" when that is not Andromeda's own Time icon: an icon
  // theme's clock stays as drawn.
  [[nodiscard]] std::string clockFacePath(const std::string& iconPath);

  [[nodiscard]] ClockHands addClockHands(
      Renderer& renderer, Image& face, float size, int decodeSize, const std::optional<ColorSpec>& tint,
      const std::function<void()>& ready = {}
  );

  // Turns the hands to the local time. True when they moved.
  bool syncClockHands(const ClockHands& hands);

} // namespace shell::dock
