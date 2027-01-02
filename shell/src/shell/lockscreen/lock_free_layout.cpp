#include "shell/lockscreen/lock_free_layout.h"

#include "shell/desktop/widget_layout.h"
#include "widgets/widget_guides.h"

#include <algorithm>
#include <iterator>
#include <vector>

namespace lock_free {

  namespace {

    desktop_widgets::WidgetBox widgetBox(const AuthRect& r) { return {r.x, r.y, r.w, r.h}; }

    template <typename Guide> Placed guided(Guide guide, const AuthRect& box, const Field& field) {
      if (field.loose) {
        return {box};
      }
      std::vector<desktop_widgets::WidgetBox> others;
      others.reserve(field.others.size());
      std::ranges::transform(field.others, std::back_inserter(others), widgetBox);
      const desktop_widgets::Guided at = guide(
          widgetBox(box),
          desktop_widgets::GuideField{
              .width = field.width,
              .height = field.height,
              .margin = desktop_widgets::kGuideMargin * field.scale,
              .reach = desktop_widgets::kGuideReach * field.scale,
              .others = others,
          }
      );
      return {{at.box.x, at.box.y, at.box.width, at.box.height}, at.x, at.y};
    }

  } // namespace

  AuthRect kept(AuthRect box, const Field& field) {
    box.x = std::clamp(box.x, -box.w * 0.5F, field.width - box.w * 0.5F);
    box.y = std::clamp(box.y, -box.h * 0.5F, field.height - box.h * 0.5F);
    return box;
  }

  Placed moved(const AuthRect& box, const Field& field) {
    Placed at = guided(desktop_widgets::guideMove, box, field);
    at.box = kept(at.box, field);
    return at;
  }

  Placed sized(const AuthRect& box, const Field& field) {
    Placed at = guided(desktop_widgets::guideSize, box, field);
    const float least = desktop_widgets::kLeastExtent * field.scale;
    at.box.w = std::max(least, at.box.w);
    at.box.h = std::max(least, at.box.h);
    return at;
  }

  AuthRect nudged(AuthRect box, int dx, int dy, bool far, bool resize, const Field& field) {
    const float step = (far ? desktop_widgets::kFarStep : desktop_widgets::kArrowStep) * field.scale;
    const float x = static_cast<float>(dx) * step;
    const float y = static_cast<float>(dy) * step;
    if (resize) {
      const float least = desktop_widgets::kLeastExtent * field.scale;
      box.w = std::max(least, box.w + x);
      box.h = std::max(least, box.h + y);
      return box;
    }
    box.x += x;
    box.y += y;
    return kept(box, field);
  }

} // namespace lock_free
