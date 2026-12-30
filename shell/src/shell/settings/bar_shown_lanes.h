#pragma once

#include "bar/bar_settings.h"
#include "config/config_types.h"

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The lanes Settings lists and edits. An islands bar nobody arranged draws the lanes of bar/island_lanes.h, not the
// ones its config holds, so the page reads what the bar draws, and the first edit writes the whole bar down.
namespace settings {

  // What the lane at {"bar", name, lane} or {"bar", name, "monitor", match, lane} draws.
  [[nodiscard]] std::vector<std::string> shownLane(const Config& cfg, const std::vector<std::string>& lanePath);

  // Whether the bar of the lane has `widget`, in any of its lanes or their groups.
  [[nodiscard]] bool barHas(const Config& cfg, const std::vector<std::string>& lanePath, std::string_view widget);

  // How many widgets a bar shows: the breaks and lines between them are none.
  [[nodiscard]] std::size_t shownWidgetCount(const BarConfig& bar);

  // Whether the lane is the one a fresh islands bar has.
  [[nodiscard]] bool laneAsShipped(const Config& cfg, const std::vector<std::string>& lanePath);

  // Adds what else the bar draws beside a changed lane. With only the changed one written the bar would count as
  // arranged, and its other lanes would fall back to what the config holds.
  void keepOtherLanes(const Config& cfg, std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>>& values);

  // For `cfg` after a lane was reset: the lane to write when dropping the user's own did not bring the shipped one
  // back.
  [[nodiscard]] std::optional<std::vector<std::string>>
  laneToRestore(const Config& cfg, const std::vector<std::string>& lanePath);

} // namespace settings
