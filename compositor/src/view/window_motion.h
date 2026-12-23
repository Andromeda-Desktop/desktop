#pragma once

extern "C" {
#include <wlr/util/box.h>
}

#include <array>

namespace andromeda {

  // What a moving window shows at one instant, in layout coordinates, so another motion can go on from it.
  struct WindowMotion {
    wlr_box box{};
    std::array<double, 4> speed{}; // x, y, width and height, px per second
    double alpha = 1.0;
    double alphaSpeed = 0.0; // per second
  };

  [[nodiscard]] constexpr std::array<double, 4> boxTravel(const wlr_box& from, const wlr_box& to) {
    return {
        static_cast<double>(to.x - from.x), static_cast<double>(to.y - from.y),
        static_cast<double>(to.width - from.width), static_cast<double>(to.height - from.height)
    };
  }

  // The speed of a box that travels `from` -> `to` while its progress runs at `progressSpeed` per second.
  [[nodiscard]] constexpr std::array<double, 4>
  boxSpeed(const wlr_box& from, const wlr_box& to, double progressSpeed) {
    std::array<double, 4> speed = boxTravel(from, to);
    for (double& edge : speed) {
      edge *= progressSpeed;
    }
    return speed;
  }

  // The progress speed, per second, that keeps a box at `speed` as close as one timeline `from` -> `to` can.
  [[nodiscard]] constexpr double
  progressSpeed(const wlr_box& from, const wlr_box& to, const std::array<double, 4>& speed) {
    const std::array<double, 4> travel = boxTravel(from, to);
    double along = 0.0;
    double squared = 0.0;
    for (std::size_t i = 0; i < travel.size(); ++i) {
      along += travel[i] * speed[i];
      squared += travel[i] * travel[i];
    }
    return squared > 0.0 ? along / squared : 0.0;
  }

} // namespace andromeda
