#include "shell/switcher/window_switcher_settings.h"

#include "config/config_types.h"
#include "shell/switcher/window_switcher_settings_schema.h"

using namespace andromeda::config::schema;

namespace {

  constexpr EnumOption<WindowSwitcherStyle> kStyles[] = {
      {WindowSwitcherStyle::Carousel, "carousel", "settings.options.shell.window-switcher-style.carousel"},
      {WindowSwitcherStyle::Compact, "compact", "settings.options.shell.window-switcher-style.compact"},
  };

} // namespace

const WindowSwitcherSettings& windowSwitcherSettings(const Config& config) {
  return config.shell.features.get<WindowSwitcherSettings>();
}

const Schema<WindowSwitcherSettings>& windowSwitcherSettingsSchema() {
  static const Schema<WindowSwitcherSettings> s = {
      enumField(
          &WindowSwitcherSettings::style, "style", kStyles,
          RowSpec{
              .kind = RowSpec::Kind::Select,
              .section = "windows",
              .group = "window-switcher",
              .label = "shell.window-switcher-style",
              .tags = "window switcher alt tab style carousel compact",
          }
      ),
      field(
          &WindowSwitcherSettings::mru, "mru",
          RowSpec{
              .section = "windows",
              .group = "window-switcher",
              .label = "shell.window-switcher-mru",
              .tags = "window switcher alt tab mru most recently used",
          }
      ),
      field(
          &WindowSwitcherSettings::showAllOutputs, "show_all_outputs",
          RowSpec{
              .section = "windows",
              .group = "window-switcher",
              .label = "shell.window-switcher-show-all-outputs",
              .tags = "window switcher alt tab monitor display output screen all current",
          }
      ),
      field(
          &WindowSwitcherSettings::currentWorkspaceOnly, "current_workspace_only",
          RowSpec{
              .section = "windows",
              .group = "window-switcher",
              .label = "shell.window-switcher-current-workspace-only",
              .tags = "window switcher alt tab workspace current only filter",
          }
      ),
  };
  return s;
}

const andromeda::config::FeatureSettings& windowSwitcherFeatureSettings() {
  static const andromeda::config::FeatureSettings feature = andromeda::config::declareSettings<WindowSwitcherSettings>(
      "shell", "window_switcher", "launcher", windowSwitcherSettingsSchema()
  );
  return feature;
}
