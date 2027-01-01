#pragma once

#include "protocols/toml.h"
#include "widgets/placed_widgets.h"

#include <array>
#include <optional>
#include <string_view>

// The saved form of a desktop widget's spot: the free keys of version 4, the grid keys of version 3, or the
// free-position keys before it.
namespace widgets {

  inline constexpr std::array<std::string_view, 4> kFreeSpotKeys{"x", "y", "width", "height"};

  // A span that is no named size is saved as columns and rows; with `step`, they and the place count steps of that many
  // units instead of cells (a clock).
  inline constexpr std::array<std::string_view, 10> kGridSpotKeys{"size",    "columns",     "rows",     "step",
                                                                  "column",  "row",         "quarter",  "home_column",
                                                                  "home_row", "home_quarter"};

  [[nodiscard]] std::string_view widgetSizeName(desktop_widgets::WidgetSize size);
  [[nodiscard]] std::optional<desktop_widgets::WidgetSize> widgetSizeFromName(std::string_view name);

  // `context` names the widget in the warning about an unknown size.
  [[nodiscard]] DesktopSpot readDesktopSpot(const toml::table& widget, std::string_view context);
  void writeDesktopSpot(toml::table& widget, const DesktopSpot& spot);

} // namespace widgets
