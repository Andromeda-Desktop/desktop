#pragma once

#include "config/config_types.h"
#include "config/schema/field.h"

// Per-section field schemas: the single source of truth for reading, writing,
// and validating each config section. Field order is the config_export::serialize
// emission order.
namespace andromeda::config::schema {

  const Schema<AudioConfig>& audioSchema();
  const Schema<WeatherConfig>& weatherSchema();
  const Schema<StorageConfig>& storageSchema();
  const Schema<OsdConfig>& osdSchema();
  const Schema<LockscreenConfig>& lockscreenSchema();
  const Schema<SystemConfig>& systemSchema();
  const Schema<NightLightConfig>& nightlightSchema();
  const Schema<LocationConfig>& locationSchema();
  const Schema<DesktopIconsConfig>& desktopIconsSchema();
  const Schema<DesktopWidgetsConfig>& desktopWidgetsSchema();
  const Schema<LockscreenWidgetsConfig>& lockscreenWidgetsSchema();
  const Schema<BrightnessConfig>& brightnessSchema();
  const Schema<BatteryConfig>& batterySchema();
  const Schema<BluetoothConfig>& bluetoothSchema();
  const Schema<ControlCenterConfig>& controlCenterSchema();
  const Schema<ShellConfig::PanelConfig>& panelSchema();           // [shell.panel]
  const Schema<ControlCenterConfig::CalendarTabConfig>& calendarTabRowsSchema(); // [control_center.calendar]
  const Schema<WallpaperAutomationConfig>& wallpaperAutomationRowsSchema(); // [wallpaper.automation]
  const Schema<ShellConfig::ShadowConfig>& shellShadowRowsSchema();         // [shell.shadow]
  const Schema<PluginsConfig>& pluginsSchema();
  const Schema<HotCornersConfig>& hotCornersSchema();
  const Schema<OnScreenKeyboardConfig>& onScreenKeyboardSchema();
  const Schema<CalendarConfig::Reminders>& calendarRemindersSchema();
  const Schema<CalendarConfig>& calendarSchema();
  const Schema<NotesConfig>& notesSchema();
  const Schema<HooksConfig>& hooksSchema();
  const Schema<WallpaperConfig>& wallpaperSchema();
  const Schema<ThemeConfig>& themeSchema();
  const Schema<ShellConfig>& shellSchema();
  const Schema<AccessibilityConfig>& accessibilitySchema();

  // True if `path` (a `{section, key, ...}` override path, e.g. {"shell","ui_scale"}
  // or {"bar","default","monitor","DP-1","thickness"}) resolves to a real key in the
  // schema. Lets the settings UI verify its hand-written override paths against the
  // single schema source instead of drifting silently. Pure schema resolution — no
  // ConfigService dependency.
  [[nodiscard]] bool isKnownConfigPath(const std::vector<std::string>& path);

  // The path of every setting, app-managed state included: `<name>` stands for a chosen table name, `[]` for a list
  // entry. Settings of one widget type or plugin are not here: their registries sit above this layer.
  [[nodiscard]] std::vector<std::string> settingPaths();

} // namespace andromeda::config::schema
