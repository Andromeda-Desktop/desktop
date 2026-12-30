#pragma once

#include "bar/bar_settings.h"
#include "design_tokens.h"
#include "tokens/island.h"

#include <algorithm>
#include <array>
#include <string>
#include <string_view>
#include <vector>

// The widgets of the islands bar. A bar whose lanes are all ones it has shipped so far gets the newest; a bar the user
// rearranged in any lane is theirs and stays exactly as it is (user, 2026-12-24).
namespace island_lanes {

  using Lane = std::vector<std::string>;

  // The launcher and the workspaces have one island and the app the next, so a long app name neither moves nor stretches
  // them. Then tools the user reaches for and the state of the system: two islands (user, 2026-12-23).
  inline const Lane kStart{"launcher_button", "island_workspaces", "island_break", "island_app"};
  // The language button shows only with two typing languages, the on-screen keyboard's only with a touch screen.
  // It is a tool: it does something, and says nothing about the system (user, 2026-12-27).
  inline const Lane kEnd{"tray", "shelf", "clipboard", "screenshot", "on_screen_keyboard", "island_break",
                         "typing_language", "island_network", "island_bluetooth", "island_volume", "island_battery",
                         "notifications", "control_center_button"};

  // Beside the clock: the computer's numbers, the clock (the center island, not the bar's own), what is ahead (user,
  // 2026-12-25: "left can be stats always"). For a bar along the top or the bottom. A center lane written down with what
  // the user left (`live_left`) in it stays: it is what someone picked in Settings.
  inline const Lane kCenter{"stats", "clock_room", "live_ahead"};

  // The same bar in one piece. The clock closes it, since no center island stands in the middle of it.
  inline const Lane kWholeStart{"launcher_button", "island_workspaces", "island_app"};
  inline const Lane kWholeEnd{"tray", "shelf", "clipboard", "screenshot", "on_screen_keyboard", "island_divider",
                              "typing_language", "island_network", "island_bluetooth", "island_volume", "island_battery",
                              "notifications", "control_center_button", "island_clock"};

  // Until 2026-12-23: the app before the workspaces, and a hairline before the control center.
  inline const Lane kStartBefore{"launcher_button", "island_app", "island_divider", "island_workspaces"};
  inline const Lane kEndBefore{"tray", "island_break", "island_network", "island_bluetooth", "island_volume",
                               "island_battery", "notifications", "island_divider", "control_center_button"};
  // Until 2026-12-27: the keyboard among the status symbols.
  inline const Lane kEndStatusKeyboard{"tray", "shelf", "clipboard", "screenshot", "island_break", "typing_language",
                                       "island_network", "island_bluetooth", "island_volume", "island_battery",
                                       "notifications", "on_screen_keyboard", "control_center_button"};
  // Shipped side by side for a while: the tools without the keyboard or without the language, and these without the
  // tools.
  inline const Lane kEndTools{"tray", "shelf", "clipboard", "screenshot", "island_break", "island_network",
                              "island_bluetooth", "island_volume", "island_battery", "notifications",
                              "control_center_button"};
  inline const Lane kEndToolsKeyboard{"tray", "shelf", "clipboard", "screenshot", "island_break", "island_network",
                                      "island_bluetooth", "island_volume", "island_battery", "notifications",
                                      "on_screen_keyboard", "control_center_button"};
  inline const Lane kEndLanguage{"tray", "island_break", "typing_language", "island_network", "island_bluetooth",
                                 "island_volume", "island_battery", "notifications", "on_screen_keyboard",
                                 "island_divider", "control_center_button"};
  inline const Lane kEndKeyboard{"tray", "island_break", "island_network", "island_bluetooth", "island_volume",
                                 "island_battery", "notifications", "on_screen_keyboard", "island_divider",
                                 "control_center_button"};
  inline const Lane kEndFirst{"tray", "island_network", "island_bluetooth", "island_battery", "notifications",
                              "island_divider", "control_center_button"};

  [[nodiscard]] inline bool shipped(const BarConfig& bar) {
    const BarConfig unset;
    return std::ranges::contains(std::array{unset.startWidgets, kStart, kStartBefore}, bar.startWidgets)
        && (bar.centerWidgets == unset.centerWidgets || bar.centerWidgets == kCenter)
        && std::ranges::contains(std::array{unset.endWidgets, kEnd, kEndStatusKeyboard, kEndTools, kEndToolsKeyboard,
                                            kEndLanguage, kEndKeyboard, kEndBefore, kEndFirst}, bar.endWidgets);
  }

  inline void apply(BarConfig& bar) {
    if (shipped(bar)) {
      if (bar.startWidgets == kStart
          && std::ranges::contains(std::array{kEnd, kEndStatusKeyboard, kEndTools, kEndToolsKeyboard}, bar.endWidgets)
          && bar.centerWidgets.empty()) {
        bar.endWidgets = kEnd;
        return; // the newest lanes written down with nothing beside the clock: the user took the pills out
      }
      bar.startWidgets = kStart;
      bar.endWidgets = kEnd;
      if (bar.position == "top" || bar.position == "bottom") {
        bar.centerWidgets = kCenter;
      }
    } else if (bar.endWidgets == kEndFirst) {
      bar.endWidgets = kEndLanguage; // volume has stood with the status symbols since before the tools came
    }
  }

  // What the lanes and the gap of `bar` come to on the screen. The bar is drawn from this and Settings lists it.
  inline void resolve(BarConfig& bar) {
    const bool own = !shipped(bar);
    if (bar.islands) {
      apply(bar);
    } else if (own) {
      return;
    } else {
      bar.startWidgets = kWholeStart;
      bar.centerWidgets.clear();
      bar.endWidgets = kWholeEnd;
    }
    if (!own && bar.widgetSpacing == BarConfig{}.widgetSpacing) {
      bar.widgetSpacing = static_cast<std::int32_t>(Tokens::componentIslandSymbolGap);
    }
  }

} // namespace island_lanes

// The classic widget an island_* component stands for; its [widget.*] config, gestures and IPC type come from there.
[[nodiscard]] inline std::string islandBaseWidgetName(std::string_view name) {
  if (!name.starts_with("island_")) {
    return std::string(name);
  }
  return name == "island_app" ? "active_window" : std::string(name.substr(7));
}
