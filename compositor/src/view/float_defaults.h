#pragma once

#include "settings/window_position.h"

#include <array>
#include <optional>

extern "C" {
#include <wlr/util/box.h>
}

namespace andromeda {

  class ScrollingLayout;
  struct ResolvedWindowRule;
  struct SizeHints;

  // Floating size and position a rule asked for, in their configured units until the first float transition takes them.
  class FloatDefaults {
  public:
    void setWidth(const ResolvedWindowRule& rule);
    void setHeight(const ResolvedWindowRule& rule);
    void setPosition(const ResolvedWindowRule& rule);
    void clear() { *this = {}; }

    [[nodiscard]] bool waiting() const { return m_widthPx || m_heightPx || m_width || m_height || m_position; }
    // The size with each waiting axis applied. A fraction keeps waiting while the usable area has no extent.
    [[nodiscard]] std::array<int, 2> takeSize(std::array<int, 2> size, const wlr_box& usable, const SizeHints& hints);
    [[nodiscard]] const std::optional<WindowPosition>& position() const { return m_position; }
    void dropPosition() { m_position.reset(); }

  private:
    std::optional<int> m_widthPx;
    std::optional<int> m_heightPx;
    std::optional<double> m_width;
    std::optional<double> m_height;
    std::optional<WindowPosition> m_position;
  };

  // The scrolling extent a window gets back when it returns to tiled. A pixel rule stays pixel-based until first use.
  class SavedExtent {
  public:
    void setFromRule(const ResolvedWindowRule& rule);
    void setPixels(int pixels) { m_pixels = pixels; }
    void setFraction(double fraction);
    void clear() { *this = {}; }

    [[nodiscard]] bool empty() const { return !m_pixels && !m_fraction; }
    void applyTo(ScrollingLayout& layout, int column, int viewport) const;

  private:
    std::optional<int> m_pixels;
    std::optional<double> m_fraction;
  };

} // namespace andromeda
