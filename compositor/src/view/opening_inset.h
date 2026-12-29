#pragma once

#include <algorithm>
#include <cmath>
#include <optional>

extern "C" {
#include <wlr/util/box.h>
}

namespace andromeda {

  // Where an opening window's picture starts: a box such as its launch icon, or its own place scaled and slid.
  class OpeningInset {
  public:
    void setScale(double scale) { m_scale = scale; }
    void setSlide(int pixels) { m_slide = pixels; }
    void setFrom(std::optional<wlr_box> box) { m_from = box; }
    void clear() { *this = {}; }

    [[nodiscard]] bool active() const { return m_scale < 1.0 || m_slide != 0 || m_from.has_value(); }
    [[nodiscard]] double scale() const { return m_scale; }
    [[nodiscard]] const std::optional<wlr_box>& from() const { return m_from; }

    // The start for a window that rests at `rest`.
    [[nodiscard]] wlr_box startFor(const wlr_box& rest) const {
      if (m_from) {
        return *m_from;
      }
      const int width = static_cast<int>(std::lround(rest.width * m_scale));
      const int height = static_cast<int>(std::lround(rest.height * m_scale));
      return {
          .x = rest.x + (rest.width - width) / 2,
          .y = rest.y + (rest.height - height) / 2 + m_slide,
          .width = width,
          .height = height,
      };
    }

    // The picture on its way from the start (0) to `rest` (1). A start box keeps the overshoot of the open spring, so
    // the window settles into its box; a scale or slide stops at rest.
    [[nodiscard]] wlr_box boxAt(const wlr_box& rest, double progress) const {
      if (m_from) {
        const auto at = [&](int from, int to) { return static_cast<int>(std::lround(std::lerp(from, to, progress))); };
        return {
            .x = at(m_from->x, rest.x),
            .y = at(m_from->y, rest.y),
            .width = at(m_from->width, rest.width),
            .height = at(m_from->height, rest.height),
        };
      }
      const double settled = std::clamp(progress, 0.0, 1.0);
      const double scale = std::lerp(m_scale, 1.0, settled);
      const int width = static_cast<int>(std::lround(rest.width * scale));
      const int height = static_cast<int>(std::lround(rest.height * scale));
      return {
          .x = rest.x + (rest.width - width) / 2,
          .y = rest.y + (rest.height - height) / 2 + static_cast<int>(std::lround(std::lerp(m_slide, 0.0, settled))),
          .width = width,
          .height = height,
      };
    }

  private:
    double m_scale = 1.0;
    int m_slide = 0;
    std::optional<wlr_box> m_from;
  };

} // namespace andromeda
