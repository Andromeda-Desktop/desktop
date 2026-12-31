#include "shell/settings/bar_shown_lanes.h"

#include "bar/island_lanes.h"
#include "shell/settings/bar_widget_editor.h"
#include "shell/settings/settings_registry.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <set>
#include <string_view>

namespace settings {

  namespace {

    using Lane = std::vector<std::string>;
    using Path = std::vector<std::string>;

    constexpr std::array<std::string_view, 3> kLaneNames{"start", "center", "end"};

    const Lane& laneOf(const BarConfig& bar, std::string_view name) {
      return name == "start" ? bar.startWidgets : name == "center" ? bar.centerWidgets : bar.endWidgets;
    }

    // The bar a lane path stands in, as its config has it.
    std::optional<BarConfig> writtenBar(const Config& cfg, const Path& lanePath) {
      if (!isBarWidgetListPath(lanePath)) {
        return std::nullopt;
      }
      const BarConfig* bar = findBar(cfg, lanePath[1]);
      if (bar == nullptr) {
        return std::nullopt;
      }
      if (lanePath.size() >= 5 && lanePath[2] == "monitor") {
        if (const BarMonitorOverride* screen = findMonitorOverride(*bar, lanePath[3]); screen != nullptr) {
          return resolveBarMonitorOverride(*bar, *screen);
        }
      }
      return *bar;
    }

    BarConfig drawn(BarConfig bar) {
      island_lanes::resolve(bar); // as barForOutput
      return bar;
    }

    Lane freshLane(const BarConfig& like, std::string_view name) {
      BarConfig fresh;
      fresh.position = like.position;
      fresh.islands = like.islands;
      return laneOf(drawn(std::move(fresh)), name);
    }

    Path sibling(const Path& lanePath, std::string_view key) {
      Path out(lanePath.begin(), lanePath.end() - 1);
      out.emplace_back(key);
      return out;
    }

  } // namespace

  std::vector<std::string> shownLane(const Config& cfg, const std::vector<std::string>& lanePath) {
    auto bar = writtenBar(cfg, lanePath);
    return bar.has_value() ? laneOf(drawn(std::move(*bar)), lanePath.back()) : Lane{};
  }

  bool barHas(const Config& cfg, const std::vector<std::string>& lanePath, std::string_view widget) {
    const auto written = writtenBar(cfg, lanePath);
    if (!written.has_value()) {
      return false;
    }
    const BarConfig bar = drawn(*written);
    return std::ranges::any_of(kLaneNames, [&](std::string_view name) {
      const Lane& lane = laneOf(bar, name);
      return std::ranges::contains(lane, widget) || std::ranges::any_of(bar.widgetCapsuleGroups, [&](const auto& group) {
               return std::ranges::contains(lane, "group:" + group.id) && std::ranges::contains(group.members, widget);
             });
    });
  }

  std::size_t shownWidgetCount(const BarConfig& bar) {
    const BarConfig shown = drawn(bar);
    std::size_t count = 0;
    for (const auto name : kLaneNames) {
      count += static_cast<std::size_t>(std::ranges::count_if(laneOf(shown, name), [](const std::string& widget) {
        return widget != "island_break" && widget != "island_divider" && widget != "island_spacer";
      }));
    }
    return count;
  }

  bool laneAsShipped(const Config& cfg, const std::vector<std::string>& lanePath) {
    const auto bar = writtenBar(cfg, lanePath);
    return bar.has_value() && shownLane(cfg, lanePath) == freshLane(*bar, lanePath.back());
  }

  void
  keepOtherLanes(const Config& cfg, std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>>& values) {
    std::set<Path> written;
    std::vector<Path> lanes;
    for (const auto& [path, value] : values) {
      written.insert(path);
      if (isBarWidgetListPath(path)) {
        lanes.push_back(path);
      }
    }
    const auto keep = [&](Path path, ConfigOverrideValue value) {
      if (written.insert(path).second) {
        values.emplace_back(std::move(path), std::move(value));
      }
    };
    for (const auto& lanePath : lanes) {
      const auto bar = writtenBar(cfg, lanePath);
      if (!bar.has_value()) {
        continue;
      }
      const BarConfig shown = drawn(*bar);
      for (const auto name : kLaneNames) {
        if (laneOf(shown, name) != laneOf(*bar, name)) {
          keep(sibling(lanePath, name), laneOf(shown, name));
        }
      }
      if (shown.widgetSpacing != bar->widgetSpacing) {
        keep(sibling(lanePath, "widget_spacing"), static_cast<std::int64_t>(shown.widgetSpacing));
      }
    }
  }

  std::optional<std::vector<std::string>> laneToRestore(const Config& cfg, const std::vector<std::string>& lanePath) {
    const auto bar = writtenBar(cfg, lanePath);
    if (!bar.has_value()
        || lanePath.size() >= 5
        || laneOf(*bar, lanePath.back()) != laneOf(BarConfig{}, lanePath.back())
        || laneAsShipped(cfg, lanePath)) {
      return std::nullopt;
    }
    return freshLane(*bar, lanePath.back());
  }

} // namespace settings
