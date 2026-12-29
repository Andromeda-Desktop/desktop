#include "view/float_defaults.h"

#include "layout/scrolling.h"
#include "settings/window_rule.h"
#include "view/floating.h"
#include "view/size_hints.h"

namespace andromeda {

  void FloatDefaults::setWidth(const ResolvedWindowRule& rule) {
    m_widthPx = rule.defaultFloatingWidthPx;
    m_width = rule.defaultFloatingWidth;
  }

  void FloatDefaults::setHeight(const ResolvedWindowRule& rule) {
    m_heightPx = rule.defaultFloatingHeightPx;
    m_height = rule.defaultFloatingHeight;
  }

  void FloatDefaults::setPosition(const ResolvedWindowRule& rule) { m_position = rule.defaultPosition; }

  std::array<int, 2> FloatDefaults::takeSize(std::array<int, 2> size, const wlr_box& usable, const SizeHints& hints) {
    if (m_widthPx) {
      size[0] = clampWidth(*m_widthPx, hints);
      m_widthPx.reset();
      m_width.reset();
    } else if (m_width && usable.width > 0) {
      size[0] = clampWidth(floatingFractionSize(*m_width, usable.width), hints);
      m_width.reset();
    }
    if (m_heightPx) {
      size[1] = clampHeight(*m_heightPx, hints);
      m_heightPx.reset();
      m_height.reset();
    } else if (m_height && usable.height > 0) {
      size[1] = clampHeight(floatingFractionSize(*m_height, usable.height), hints);
      m_height.reset();
    }
    return size;
  }

  void SavedExtent::setFromRule(const ResolvedWindowRule& rule) {
    m_pixels = rule.defaultScrollingExtentPx;
    m_fraction = rule.defaultScrollingExtent;
  }

  void SavedExtent::setFraction(double fraction) {
    m_pixels.reset();
    m_fraction = fraction;
  }

  void SavedExtent::applyTo(ScrollingLayout& layout, int column, int viewport) const {
    if (m_pixels) {
      layout.setWidthFromPixels(column, viewport, *m_pixels);
    } else if (m_fraction) {
      layout.setWidthFraction(column, *m_fraction);
    }
  }

} // namespace andromeda
