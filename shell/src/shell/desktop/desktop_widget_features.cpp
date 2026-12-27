#include "shell/desktop/desktop_widget_features.h"

#include "shell/desktop/desktop_widget_settings_registry.h"
#include "widgets/login_box_type.h"
#include "widgets/placed_widgets.h"

#include <algorithm>

namespace desktop_settings {
  namespace {

    bool isDesktopWidgetType(std::string_view type) {
      return std::ranges::any_of(desktopWidgetTypeSpecs(), [type](const auto& spec) { return spec.type == type; });
    }

    bool isLockscreenWidgetType(std::string_view type) {
      return type == lockscreen_login_box::kWidgetType || isDesktopWidgetType(type);
    }

    constexpr widgets::PlacedKind kDesktop{
        .section = "desktop_widgets",
        .name = "desktop",
        .isBuiltInType = isDesktopWidgetType,
        .schemaOf = desktopWidgetSettingSchema,
    };
    constexpr widgets::PlacedKind kLockscreen{
        .section = "lockscreen_widgets",
        .name = "lockscreen",
        .isBuiltInType = isLockscreenWidgetType,
        .schemaOf = desktopWidgetSettingSchema,
    };

  } // namespace

  const andromeda::config::HeldFeature& desktopWidgetsFeature() {
    static const andromeda::config::HeldFeature feature{
        .read =
            [](const toml::table& root, Config& config) {
              if (const auto* section = root[kDesktop.section].as_table()) {
                auto& out = config.desktopWidgets;
                widgets::readPlacedWidgets(
                    *section, kDesktop, out.enabled, out.schemaVersion, out.grid, out.widgets
                );
              }
            },
        .validate =
            [](const toml::table& root, andromeda::config::schema::Diagnostics& diag,
               andromeda::config::ValidationScope& scope) {
              widgets::validatePlacedWidgets(root, kDesktop, diag, scope);
            },
        .restore =
            [](Config& candidate, const Config& active, std::string_view ownerPath) {
              return widgets::restorePlacedWidget(
                  candidate.desktopWidgets.widgets, active.desktopWidgets.widgets, kDesktop, ownerPath
              );
            },
        .overrideInEffect = nullptr,
    };
    return feature;
  }

  const andromeda::config::HeldFeature& lockscreenWidgetsFeature() {
    static const andromeda::config::HeldFeature feature{
        .read =
            [](const toml::table& root, Config& config) {
              if (const auto* section = root[kLockscreen.section].as_table()) {
                auto& out = config.lockscreenWidgets;
                widgets::readPlacedWidgets(
                    *section, kLockscreen, out.enabled, out.schemaVersion, out.grid, out.widgets
                );
              }
            },
        .validate =
            [](const toml::table& root, andromeda::config::schema::Diagnostics& diag,
               andromeda::config::ValidationScope& scope) {
              widgets::validatePlacedWidgets(root, kLockscreen, diag, scope);
            },
        .restore =
            [](Config& candidate, const Config& active, std::string_view ownerPath) {
              return widgets::restorePlacedWidget(
                  candidate.lockscreenWidgets.widgets, active.lockscreenWidgets.widgets, kLockscreen, ownerPath
              );
            },
        .overrideInEffect = nullptr,
    };
    return feature;
  }

} // namespace desktop_settings
