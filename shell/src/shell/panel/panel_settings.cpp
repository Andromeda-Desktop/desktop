#include "shell/panel/panel_settings.h"

#include "config/config_types.h"
#include "config/schema/ranges.h"
#include "shell/panel/panel_settings_schema.h"

using namespace andromeda::config::schema;

const ShellPanelConfig& panelSettings(const Config& config) { return config.shell.features.get<ShellPanelConfig>(); }

const Schema<ShellPanelConfig>& panelSettingsSchema() {
  static const Schema<ShellPanelConfig> s = {
      retiredField<ShellPanelConfig>("session_placement"),
      retiredField<ShellPanelConfig>("session_position"),
      retiredField<ShellPanelConfig>("transparency_mode"),
      enumField(&ShellPanelConfig::controlCenterPlacement, "control_center_placement", kPanelPlacements),
      field(&ShellPanelConfig::launcherPosition, "launcher_position"),
      field(&ShellPanelConfig::floatingOffset, "floating_offset", Range<std::int64_t>{0, 100}),
      field(&ShellPanelConfig::openNearClickControlCenter, "open_near_click_control_center"),
  };
  return s;
}

const andromeda::config::FeatureSettings& panelFeatureSettings() {
  static const andromeda::config::FeatureSettings feature =
      andromeda::config::declareSettings<ShellPanelConfig>("shell", "panel", "shadow", panelSettingsSchema());
  return feature;
}
