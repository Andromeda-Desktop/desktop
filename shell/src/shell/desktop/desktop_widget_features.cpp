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
        .knowsWidgetPaths = true,
        .gridVersion = kDesktopWidgetsSchemaVersion,
    };
    constexpr widgets::PlacedKind kLockscreen{
        .section = "lockscreen_widgets",
        .name = "lockscreen",
        .isBuiltInType = isLockscreenWidgetType,
        .schemaOf = desktopWidgetSettingSchema,
        .knowsWidgetPaths = false,
    };

    bool restoreDesktopWidget(Config& candidate, const Config& active, std::string_view ownerPath) {
      return widgets::restorePlacedWidget(
          candidate.features.get<DesktopWidgetsConfig>().widgets, active.features.get<DesktopWidgetsConfig>().widgets,
          kDesktop, ownerPath
      );
    }

    bool restoreLockscreenWidget(Config& candidate, const Config& active, std::string_view ownerPath) {
      return widgets::restorePlacedWidget(
          candidate.features.get<LockscreenWidgetsConfig>().widgets,
          active.features.get<LockscreenWidgetsConfig>().widgets, kLockscreen, ownerPath
      );
    }

  } // namespace

  const andromeda::config::FeatureSettings& desktopWidgetsFeature() {
    static const andromeda::config::FeatureSettings feature = widgets::declarePlacedSection<DesktopWidgetsConfig>(
        kDesktop, "hooks", widgets::desktopWidgetsSchema, restoreDesktopWidget
    );
    return feature;
  }

  const andromeda::config::FeatureSettings& lockscreenWidgetsFeature() {
    static const andromeda::config::FeatureSettings feature = widgets::declarePlacedSection<LockscreenWidgetsConfig>(
        kLockscreen, "desktop_widgets", widgets::lockscreenWidgetsSchema, restoreLockscreenWidget
    );
    return feature;
  }

} // namespace desktop_settings
