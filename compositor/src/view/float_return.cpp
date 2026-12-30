#include "view/float_return.h"

#include <algorithm>
#include <cmath>

namespace andromeda {

  void FloatReturn::maximizeUnderFullscreen(const wlr_box& maximizedBox) {
    m_maximize = m_fullscreen ? std::optional<FloatRestore>{*m_fullscreen} : std::nullopt;
    m_maximizedBox = maximizedBox;
    m_fullscreen = maximizedBox;
  }

  void FloatReturn::unmaximizeUnderFullscreen() {
    const std::optional<FloatRestore> restore = takeMaximize();
    const wlr_box* box = boxOf(restore);
    m_fullscreen = box != nullptr ? std::optional{*box} : std::nullopt;
  }

  void FloatReturn::clearSnap() {
    m_snap.reset();
    m_snappedBox = {};
  }

  void FloatReturn::remap(const wlr_box& previousArea, const wlr_box& targetArea) {
    if (previousArea.width <= 0 || previousArea.height <= 0 || targetArea.width <= 0 || targetArea.height <= 0) {
      return;
    }
    const auto moved = [&](wlr_box box) {
      const double xFraction = static_cast<double>(box.x - previousArea.x) / previousArea.width;
      const double yFraction = static_cast<double>(box.y - previousArea.y) / previousArea.height;
      const int newX = targetArea.x + static_cast<int>(std::lround(xFraction * targetArea.width));
      const int newY = targetArea.y + static_cast<int>(std::lround(yFraction * targetArea.height));
      box.x = std::clamp(newX, targetArea.x, targetArea.x + std::max(0, targetArea.width - box.width));
      box.y = std::clamp(newY, targetArea.y, targetArea.y + std::max(0, targetArea.height - box.height));
      return box;
    };
    if (const wlr_box* box = maximizeBox()) {
      m_maximize = moved(*box);
    }
    if (m_fullscreen) {
      m_fullscreen = moved(*m_fullscreen);
    }
  }

} // namespace andromeda
