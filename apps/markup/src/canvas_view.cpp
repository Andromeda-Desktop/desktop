#include "canvas_view.h"

#include <algorithm>
#include <cmath>

namespace markup_app {

  using markup::AnnotationPoint;
  using markup::AnnotationRect;

  AnnotationPoint CanvasView::toMarks(double x, double y) const {
    return {.x = part.x + ((x - picture.x) / perUnit()), .y = part.y + ((y - picture.y) / perUnit())};
  }

  AnnotationPoint CanvasView::toCanvas(AnnotationPoint point) const {
    return {.x = picture.x + ((point.x - part.x) * perUnit()), .y = picture.y + ((point.y - part.y) * perUnit())};
  }

  AnnotationRect CanvasView::toCanvas(const AnnotationRect& rect) const {
    const AnnotationPoint at = toCanvas(AnnotationPoint{.x = rect.x, .y = rect.y});
    return {.x = at.x, .y = at.y, .width = rect.width * perUnit(), .height = rect.height * perUnit()};
  }

  CanvasView
  placeResult(Size room, const AnnotationRect& part, double unit, const markup::AnnotationFrame& frame, double most) {
    const int width = std::max(1, static_cast<int>(std::lround(part.width * unit)));
    const int height = std::max(1, static_cast<int>(std::lround(part.height * unit)));
    const markup::FrameLayout layout = markup::layoutFrame(width, height, frame);
    CanvasView view{.unit = unit, .part = part};
    view.scale = std::max(0.001, std::min({room.width / layout.width, room.height / layout.height, most}));
    // On whole pixels, so a picture that is shown as large as it is stays sharp.
    view.frame = {
        .x = std::round((room.width - (layout.width * view.scale)) / 2.0),
        .y = std::round((room.height - (layout.height * view.scale)) / 2.0),
        .width = layout.width * view.scale,
        .height = layout.height * view.scale,
    };
    view.picture = {
        .x = view.frame.x + (layout.x * view.scale),
        .y = view.frame.y + (layout.y * view.scale),
        .width = width * view.scale,
        .height = height * view.scale,
    };
    return view;
  }

  std::array<AnnotationPoint, kCropHandles> cropHandles(const AnnotationRect& crop) {
    const double left = crop.x;
    const double middleX = crop.x + (crop.width / 2.0);
    const double right = crop.x + crop.width;
    const double top = crop.y;
    const double middleY = crop.y + (crop.height / 2.0);
    const double bottom = crop.y + crop.height;
    return {{
        {.x = left, .y = top},
        {.x = middleX, .y = top},
        {.x = right, .y = top},
        {.x = right, .y = middleY},
        {.x = right, .y = bottom},
        {.x = middleX, .y = bottom},
        {.x = left, .y = bottom},
        {.x = left, .y = middleY},
    }};
  }

  AnnotationRect moveCropHandle(
      const AnnotationRect& crop, std::size_t handle, AnnotationPoint point, const AnnotationRect& bounds, double least
  ) {
    double left = crop.x;
    double top = crop.y;
    double right = crop.x + crop.width;
    double bottom = crop.y + crop.height;
    const bool atLeft = handle == 0 || handle == 6 || handle == 7;
    const bool atRight = handle == 2 || handle == 3 || handle == 4;
    const bool atTop = handle <= 2;
    const bool atBottom = handle >= 4 && handle <= 6;
    // A crop that is already shorter than `least` may stay so.
    if (atLeft) {
      left = std::clamp(point.x, bounds.x, std::max(bounds.x, right - least));
    } else if (atRight) {
      const double end = bounds.x + bounds.width;
      right = std::clamp(point.x, std::min(end, left + least), end);
    }
    if (atTop) {
      top = std::clamp(point.y, bounds.y, std::max(bounds.y, bottom - least));
    } else if (atBottom) {
      const double end = bounds.y + bounds.height;
      bottom = std::clamp(point.y, std::min(end, top + least), end);
    }
    return {.x = left, .y = top, .width = right - left, .height = bottom - top};
  }

  AnnotationRect moveCrop(const AnnotationRect& crop, double dx, double dy, const AnnotationRect& bounds) {
    return {
        .x = std::clamp(crop.x + dx, bounds.x, std::max(bounds.x, bounds.x + bounds.width - crop.width)),
        .y = std::clamp(crop.y + dy, bounds.y, std::max(bounds.y, bounds.y + bounds.height - crop.height)),
        .width = crop.width,
        .height = crop.height,
    };
  }

  std::optional<AnnotationRect>
  cropBetween(AnnotationPoint a, AnnotationPoint b, const AnnotationRect& bounds, double least) {
    const auto inside = [&](AnnotationPoint p) {
      return AnnotationPoint{
          .x = std::clamp(p.x, bounds.x, bounds.x + bounds.width),
          .y = std::clamp(p.y, bounds.y, bounds.y + bounds.height),
      };
    };
    a = inside(a);
    b = inside(b);
    const AnnotationRect crop{
        .x = std::min(a.x, b.x), .y = std::min(a.y, b.y), .width = std::abs(a.x - b.x), .height = std::abs(a.y - b.y)
    };
    return crop.width >= least && crop.height >= least ? std::optional(crop) : std::nullopt;
  }

} // namespace markup_app
