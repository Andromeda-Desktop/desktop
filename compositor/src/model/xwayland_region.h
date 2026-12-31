#pragma once

extern "C" {
#include <wlr/util/box.h>
}

namespace andromeda {

  // How one output's part of the layout maps into X coordinates. X coordinates are `scale` times finer than layout
  // coordinates: 1, or the output's scale when X11 clients see outputs at their physical resolution.
  struct XwaylandRegion {
    wlr_box layout{};
    wlr_box x{};
    double scale = 1.0;

    [[nodiscard]] int toX(int layoutX) const;
    [[nodiscard]] int toY(int layoutY) const;
    [[nodiscard]] int toLayoutX(int x) const;
    [[nodiscard]] int toLayoutY(int y) const;
    // Lengths spanning the whole output map exactly onto its size on the other side, whatever the rounding.
    [[nodiscard]] int toXWidth(int width) const;
    [[nodiscard]] int toXHeight(int height) const;
    [[nodiscard]] int toLayoutWidth(int width) const;
    [[nodiscard]] int toLayoutHeight(int height) const;
    // The same output for a window that is drawn at layout size while the X screen is at physical size: one X pixel per
    // layout unit, from the output's corner. It covers the part of the output's X rectangle nearest that corner.
    [[nodiscard]] XwaylandRegion atLayoutSize() const;

    bool operator==(const XwaylandRegion&) const;
  };

} // namespace andromeda
