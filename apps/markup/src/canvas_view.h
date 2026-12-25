#pragma once

#include "markup/annotation_document.h"
#include "markup/annotation_frame.h"

#include <array>
#include <optional>

// Where the picture stands in the canvas, and the crop's handles. No window, so it is tested alone.
namespace markup_app {

  struct Size {
    double width = 0.0;
    double height = 0.0;
  };

  // Lengths in the canvas are its own pixels.
  struct CanvasView {
    double scale = 1.0;           // canvas pixels to a picture pixel
    double unit = 1.0;            // picture pixels to a unit of the marks
    markup::AnnotationRect part;  // of the picture, in units
    markup::AnnotationRect frame; // the whole result in the canvas
    markup::AnnotationRect picture;

    [[nodiscard]] double perUnit() const { return scale * unit; }
    [[nodiscard]] markup::AnnotationPoint toMarks(double x, double y) const;
    [[nodiscard]] markup::AnnotationPoint toCanvas(markup::AnnotationPoint point) const;
    [[nodiscard]] markup::AnnotationRect toCanvas(const markup::AnnotationRect& rect) const;
  };

  // The result in the middle of `room`, as large as it fits and never larger than `most` canvas pixels to a picture
  // pixel. `frame` is in picture pixels.
  [[nodiscard]] CanvasView placeResult(
      Size room, const markup::AnnotationRect& part, double unit, const markup::AnnotationFrame& frame, double most
  );

  // The crop's handles: the corners and the middles of the sides, clockwise from the top left.
  inline constexpr std::size_t kCropHandles = 8;
  [[nodiscard]] std::array<markup::AnnotationPoint, kCropHandles> cropHandles(const markup::AnnotationRect& crop);
  // Drags a handle to `point`; the opposite side stays. The crop stays in `bounds` and is at least `least` long.
  [[nodiscard]] markup::AnnotationRect moveCropHandle(
      const markup::AnnotationRect& crop, std::size_t handle, markup::AnnotationPoint point,
      const markup::AnnotationRect& bounds, double least
  );
  // Moves the whole crop within `bounds`.
  [[nodiscard]] markup::AnnotationRect
  moveCrop(const markup::AnnotationRect& crop, double dx, double dy, const markup::AnnotationRect& bounds);
  // The crop from one point to another within `bounds`; nothing when it is shorter than `least` on a side.
  [[nodiscard]] std::optional<markup::AnnotationRect>
  cropBetween(markup::AnnotationPoint a, markup::AnnotationPoint b, const markup::AnnotationRect& bounds, double least);

} // namespace markup_app
