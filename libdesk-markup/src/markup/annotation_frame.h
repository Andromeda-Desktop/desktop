#pragma once

#include "markup/annotation_document.h"
#include "markup/picture.h"

#include <cstdint>
#include <optional>
#include <variant>

// What the mark-up window puts around a finished picture: a background with
// space, round corners, a shadow and a shape.
namespace markup {

  // The shape of the whole picture, background included. AsIs keeps the same
  // space on every side.
  enum class FrameShape : std::uint8_t { AsIs, Square, FourThree, SixteenNine };

  struct NoBackground {
    bool operator==(const NoBackground&) const = default;
  };
  struct PlainBackground {
    AnnotationColor color;
    bool operator==(const PlainBackground&) const = default;
  };
  // From one corner to the opposite one, top left to bottom right.
  struct BlendBackground {
    AnnotationColor from;
    AnnotationColor middle;
    AnnotationColor to;
    bool operator==(const BlendBackground&) const = default;
  };
  using FrameBackground = std::variant<NoBackground, PlainBackground, BlendBackground>;

  struct FrameShadow {
    AnnotationColor color; // its alpha is how dark the shadow is
    double blur = 0.0;
    double down = 0.0;
    bool operator==(const FrameShadow&) const = default;
  };

  // Lengths are in picture pixels.
  struct AnnotationFrame {
    FrameShape shape = FrameShape::AsIs;
    FrameBackground background;
    double space = 0.0; // the least on any side
    double corner = 0.0;
    std::optional<FrameShadow> shadow;
    bool operator==(const AnnotationFrame&) const = default;
  };

  struct FrameLayout {
    int width = 0;
    int height = 0;
    // Where the picture begins; it keeps its size, pixel for pixel.
    int x = 0;
    int y = 0;
    bool operator==(const FrameLayout&) const = default;
  };
  [[nodiscard]] FrameLayout layoutFrame(int pictureWidth, int pictureHeight, const AnnotationFrame& frame);

  // The background alone, for a control that offers it.
  [[nodiscard]] Picture paintBackground(int width, int height, const FrameBackground& background);

  // The picture (straight RGBA, top row first) in its frame. An empty picture
  // stays empty.
  [[nodiscard]] Picture applyFrame(const Picture& picture, const AnnotationFrame& frame);

} // namespace markup
