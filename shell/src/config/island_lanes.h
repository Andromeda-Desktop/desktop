#pragma once

#include "config/config_types.h"

#include <algorithm>
#include <array>
#include <string>
#include <vector>

// The widgets of the islands bar. A bar whose lanes are all ones it has shipped so far gets the newest; a bar the user
// rearranged in any lane is theirs and stays exactly as it is (user, 2026-12-24).
namespace island_lanes {

  using Lane = std::vector<std::string>;

  // The launcher and the workspaces have one island and the app the next, so a long app name neither moves nor stretches
  // them. Then tools the user reaches for and the state of the system: two islands (user, 2026-12-23).
  inline const Lane kStart{"launcher_button", "island_workspaces", "island_break", "island_app"};
  // The on-screen keyboard's button shows only on a computer with a touch screen.
  inline const Lane kEnd{"tray", "shelf", "clipboard", "screenshot", "island_break", "island_network", "island_bluetooth",
                         "island_volume", "island_battery", "notifications", "on_screen_keyboard", "control_center_button"};

  // Beside the clock: what the user left, the clock (the center island, not the bar's own), what is ahead. For a bar along
  // the top or the bottom.
  inline const Lane kCenter{"live_left", "clock_room", "live_ahead"};

  // Until 2026-12-23: the app before the workspaces, and a hairline before the control center.
  inline const Lane kStartBefore{"launcher_button", "island_app", "island_divider", "island_workspaces"};
  inline const Lane kEndBefore{"tray", "island_break", "island_network", "island_bluetooth", "island_volume",
                               "island_battery", "notifications", "island_divider", "control_center_button"};
  // Shipped side by side for a while: the tools without the keyboard, and the keyboard without the tools.
  inline const Lane kEndTools{"tray", "shelf", "clipboard", "screenshot", "island_break", "island_network",
                              "island_bluetooth", "island_volume", "island_battery", "notifications",
                              "control_center_button"};
  inline const Lane kEndKeyboard{"tray", "island_break", "island_network", "island_bluetooth", "island_volume",
                                 "island_battery", "notifications", "on_screen_keyboard", "island_divider",
                                 "control_center_button"};
  inline const Lane kEndFirst{"tray", "island_network", "island_bluetooth", "island_battery", "notifications",
                              "island_divider", "control_center_button"};

  [[nodiscard]] inline bool shipped(const BarConfig& bar) {
    const BarConfig unset;
    return std::ranges::contains(std::array{unset.startWidgets, kStart, kStartBefore}, bar.startWidgets)
        && (bar.centerWidgets == unset.centerWidgets || bar.centerWidgets == kCenter)
        && std::ranges::contains(std::array{unset.endWidgets, kEnd, kEndTools, kEndKeyboard, kEndBefore, kEndFirst}, bar.endWidgets);
  }

  inline void apply(BarConfig& bar) {
    if (shipped(bar)) {
      if (bar.startWidgets == kStart && (bar.endWidgets == kEnd || bar.endWidgets == kEndTools) && bar.centerWidgets.empty()) {
        bar.endWidgets = kEnd;
        return; // the newest lanes written down with nothing beside the clock: the user took the pills out
      }
      bar.startWidgets = kStart;
      bar.endWidgets = kEnd;
      if (bar.position == "top" || bar.position == "bottom") {
        bar.centerWidgets = kCenter;
      }
    } else if (bar.endWidgets == kEndFirst) {
      bar.endWidgets = kEndKeyboard; // volume has stood with the status symbols since before the tools came
    }
  }

} // namespace island_lanes
