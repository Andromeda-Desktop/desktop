#pragma once

#include "config/config_types.h"
#include "config/island_lanes.h"
#include "dock/dock_settings.h"

#include <algorithm>
#include <iterator>
#include <vector>

// The dock as a pill in the panel (user, 2026-12-24): the apps after the workspaces, in the place of the app's name,
// and the Trash beside the Shelf. The bar's lanes as the user saved them never change: this only says what stands in
// them, so the same bar has its app name back when the dock leaves.
namespace dock_panel {

  inline constexpr const char* kApps = "dock_apps";
  inline constexpr const char* kTrash = "dock_trash";

  // An islands bar along the top or the bottom has room for the pill; a side bar and a full-width bar do not.
  [[nodiscard]] inline bool canHold(const BarConfig& bar) {
    return bar.enabled && bar.islands && (bar.position == "top" || bar.position == "bottom");
  }

  // Whether `dock` lives in `bar`, both resolved for one output. Left to itself it does so only at the bottom, only
  // from its own default place, and never in a bar the user rearranged.
  [[nodiscard]] inline bool shown(const DockSettings& dock, const BarConfig& bar) {
    if (!dock.enabled || !canHold(bar) || dock.place == DockPlace::Edge) {
      return false;
    }
    return dock.place == DockPlace::Panel
        || (bar.position == "bottom" && dock.position == DockEdge::Bottom && bar.startWidgets == island_lanes::kStart);
  }

  // For Settings, which has no output at hand: the bar that would hold it, and whether any could.
  [[nodiscard]] inline const BarConfig* barShowing(const DockSettings& dock, const std::vector<BarConfig>& bars) {
    const auto it = std::ranges::find_if(bars, [&](BarConfig bar) {
      if (bar.islands) {
        island_lanes::apply(bar); // as ConfigService::resolveForOutput
      }
      return shown(dock, bar);
    });
    return it != bars.end() ? &*it : nullptr;
  }

  // The lanes of a bar that holds the dock.
  inline void apply(BarConfig& bar, const DockSettings& dock) {
    auto& start = bar.startWidgets;
    if (std::ranges::contains(start, kApps)) {
      return;
    }
    if (const auto app = std::ranges::find(start, "island_app"); app != start.end()) {
      // A break on both sides: the pill is an island of its own wherever the app's name stood.
      const auto at = start.erase(app);
      const auto index = at - start.begin();
      const bool before = index > 0 && start[static_cast<std::size_t>(index) - 1] != "island_break";
      const bool after = at != start.end() && *at != "island_break";
      island_lanes::Lane pill{kApps};
      if (before) {
        pill.insert(pill.begin(), "island_break");
      }
      if (after) {
        pill.emplace_back("island_break");
      }
      start.insert(start.begin() + index, pill.begin(), pill.end());
    } else {
      if (!start.empty()) {
        start.emplace_back("island_break");
      }
      start.emplace_back(kApps);
    }
    if (!dock.showTrash || std::ranges::contains(bar.endWidgets, kTrash)) {
      return;
    }
    auto& end = bar.endWidgets;
    if (const auto shelf = std::ranges::find(end, "shelf"); shelf != end.end()) {
      end.insert(shelf, kTrash);
    } else {
      end.insert(end.begin(), {std::string(kTrash), std::string("island_break")});
    }
  }

} // namespace dock_panel
