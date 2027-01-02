#include "widgets/widget_guides.h"

#include <array>
#include <cmath>

namespace desktop_widgets {
  namespace {

    struct Pull {
      float by = 0.0F;
      std::optional<float> line = std::nullopt;
    };

    struct Span {
      float from = 0.0F;
      float size = 0.0F;
    };

    Span across(const WidgetBox& box) { return {box.x, box.width}; }
    Span down(const WidgetBox& box) { return {box.y, box.height}; }

    // The shortest way from one of `points` to a line: the margins and the middle of the screen, and the edges and the
    // middle of each other box.
    Pull nearest(std::span<const float> points, float screen, const GuideField& field, Span (*axis)(const WidgetBox&)) {
      Pull best;
      const auto offer = [&](float line) {
        for (const float point : points) {
          const float by = line - point;
          if (std::abs(by) <= field.reach && (!best.line || std::abs(by) < std::abs(best.by))) {
            best = {by, line};
          }
        }
      };
      offer(screen * 0.5F);
      offer(field.margin);
      offer(screen - field.margin);
      for (const WidgetBox& other : field.others) {
        const Span span = axis(other);
        offer(span.from + span.size * 0.5F);
        offer(span.from);
        offer(span.from + span.size);
      }
      return best;
    }

  } // namespace

  Guided guideMove(const WidgetBox& box, const GuideField& field) {
    const std::array xs{box.x + box.width * 0.5F, box.x, box.x + box.width};
    const std::array ys{box.y + box.height * 0.5F, box.y, box.y + box.height};
    const Pull x = nearest(xs, field.width, field, across);
    const Pull y = nearest(ys, field.height, field, down);
    return {{box.x + x.by, box.y + y.by, box.width, box.height}, x.line, y.line};
  }

  Guided guideSize(const WidgetBox& box, const GuideField& field) {
    const std::array xs{box.x + box.width};
    const std::array ys{box.y + box.height};
    const Pull x = nearest(xs, field.width, field, across);
    const Pull y = nearest(ys, field.height, field, down);
    return {{box.x, box.y, box.width + x.by, box.height + y.by}, x.line, y.line};
  }

} // namespace desktop_widgets
