#pragma once

#include "config/feature_settings.h"
#include "widgets/setting_spec.h"

#include <string>
#include <string_view>
#include <vector>

namespace scripting {
  class PluginRegistry;
}

// What [desktop_widgets] and [lockscreen_widgets] share: widgets placed by hand on a screen. The owner of a section says
// which types it has and what each takes.
namespace widgets {

  struct PlacedKind {
    std::string_view section; // the root table
    std::string_view name;    // of its widgets, in a warning
    bool (*isBuiltInType)(std::string_view type);
    // What a widget of `type` takes; a null registry: the live one.
    andromeda::config::schema::WidgetSettingSchema (*schemaOf)(
        std::string_view type, scripting::PluginRegistry* registry
    );
  };

  // The widgets of the section's table, in `widget_order`; a widget with a value the load refuses is logged and left out.
  // Without a `widget` table `widgets` stays as it is.
  void readPlacedWidgets(
      const toml::table& section, const PlacedKind& kind, bool& enabled, std::int32_t& schemaVersion,
      DesktopWidgetsGridState& grid, std::vector<DesktopWidgetState>& widgets
  );

  void validatePlacedWidgets(
      const toml::table& root, const PlacedKind& kind, andromeda::config::schema::Diagnostics& diag,
      andromeda::config::ValidationScope& scope
  );

  // False when `ownerPath` names no widget of the section.
  bool restorePlacedWidget(
      std::vector<DesktopWidgetState>& candidate, const std::vector<DesktopWidgetState>& active,
      const PlacedKind& kind, std::string_view ownerPath
  );

} // namespace widgets
