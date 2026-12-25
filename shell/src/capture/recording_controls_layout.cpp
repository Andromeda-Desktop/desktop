#include "capture/recording_controls_layout.h"

#include <algorithm>
#include <format>

namespace recording {

  std::optional<LogicalRect> placeControls(const ControlsRoom& room) {
    const LogicalRect& s = room.screen;
    const LogicalRect& r = room.recorded;
    // The room inside the gap to the screen's ends.
    const int left = s.x + room.gap;
    const int top = s.y + room.gap;
    const int right = s.x + s.width - room.gap - room.width;
    const int bottom = s.y + s.height - room.gap - room.height;
    if (right < left || bottom < top) {
      return std::nullopt;
    }
    const int x = std::clamp(r.x + (r.width - room.width) / 2, left, right);
    const auto at = [&](int px, int py) {
      return LogicalRect{.x = px, .y = py, .width = room.width, .height = room.height};
    };
    if (const int under = r.y + r.height + room.gap; under <= bottom) {
      return at(x, std::max(under, top));
    }
    if (const int over = r.y - room.gap - room.height; over >= top) {
      return at(x, std::min(over, bottom));
    }
    if (!room.avoid) {
      return at(x, bottom);
    }
    if (const int beside = r.x + r.width + room.gap; beside <= right) {
      return at(std::max(beside, left), bottom);
    }
    if (const int beside = r.x - room.gap - room.width; beside >= left) {
      return at(std::min(beside, right), bottom);
    }
    return std::nullopt;
  }

  LogicalRect grow(const LogicalRect& rect, int by) {
    return {.x = rect.x - by, .y = rect.y - by, .width = rect.width + 2 * by, .height = rect.height + 2 * by};
  }

  std::string clockText(std::chrono::nanoseconds length) {
    const auto seconds = std::max<std::int64_t>(0, std::chrono::floor<std::chrono::seconds>(length).count());
    if (seconds >= 3600) {
      return std::format("{}:{:02}:{:02}", seconds / 3600, seconds / 60 % 60, seconds % 60);
    }
    return std::format("{}:{:02}", seconds / 60, seconds % 60);
  }

} // namespace recording
