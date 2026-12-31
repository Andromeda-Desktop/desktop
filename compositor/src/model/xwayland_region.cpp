#include "model/xwayland_region.h"

#include <cmath>

namespace andromeda {

  namespace {
    int scaled(int value, double factor) { return static_cast<int>(std::lround(value * factor)); }
  } // namespace

  int XwaylandRegion::toX(int layoutX) const { return x.x + scaled(layoutX - layout.x, scale); }

  int XwaylandRegion::toY(int layoutY) const { return x.y + scaled(layoutY - layout.y, scale); }

  int XwaylandRegion::toLayoutX(int xX) const { return layout.x + scaled(xX - x.x, 1.0 / scale); }

  int XwaylandRegion::toLayoutY(int xY) const { return layout.y + scaled(xY - x.y, 1.0 / scale); }

  int XwaylandRegion::toXWidth(int width) const { return width == layout.width ? x.width : scaled(width, scale); }

  int XwaylandRegion::toXHeight(int height) const { return height == layout.height ? x.height : scaled(height, scale); }

  int XwaylandRegion::toLayoutWidth(int width) const {
    return width == x.width ? layout.width : scaled(width, 1.0 / scale);
  }

  int XwaylandRegion::toLayoutHeight(int height) const {
    return height == x.height ? layout.height : scaled(height, 1.0 / scale);
  }

  XwaylandRegion XwaylandRegion::atLayoutSize() const {
    return {.layout = layout, .x = {.x = x.x, .y = x.y, .width = layout.width, .height = layout.height}};
  }

  bool XwaylandRegion::operator==(const XwaylandRegion& other) const {
    return wlr_box_equal(&layout, &other.layout) && wlr_box_equal(&x, &other.x) && scale == other.scale;
  }

} // namespace andromeda
