#pragma once

#include "markup/annotation_frame.h"

#include <cstddef>
#include <span>

// What the sidebar sets, in shares, and the frame around the picture that it makes.
namespace markup_app {

  // What can go behind the picture, in the sidebar's order; the first is nothing.
  [[nodiscard]] std::span<const markup::FrameBackground> backgrounds();

  struct Look {
    std::size_t background = 0;
    // 0 to 1.
    double space = 0.0;
    double corners = 0.0;
    double shadow = 0.0;
    markup::FrameShape shape = markup::FrameShape::AsIs;
    bool operator==(const Look&) const = default;
  };

  // The look that the first background brings to a picture that has none: a background with no space would not show.
  inline constexpr Look kFirstLook{.background = 1, .space = 0.42, .corners = 0.5, .shadow = 0.66};

  // How many picture pixels one unit of the marks is. A mark covers the same part of a small and of a very large
  // picture, so it is read as well in both.
  [[nodiscard]] double unitFor(int width, int height);

  // In picture pixels.
  [[nodiscard]] markup::AnnotationFrame frameFor(const Look& look, double unit);
  // The same frame around a picture drawn `scale` times as large.
  [[nodiscard]] markup::AnnotationFrame scaled(markup::AnnotationFrame frame, double scale);

} // namespace markup_app
