#include "alerts/battery_settings_schema.h"
#include "bar/bar_settings_schema.h"
#include "calendar/calendar_settings_schema.h"
#include "capture/picture_text_settings_schema.h"
#include "capture/screenshot_settings_schema.h"
#include "dbus/mpris/mpris_settings_schema.h"
#include "shell/greeter/greeter_sync_settings_schema.h"
#include "shell/panel/panel_settings_schema.h"
#include "config/accessibility_settings_schema.h"
#include "config/feature_settings.h"
#include "config/theme_settings_schema.h"
#include "control_center/control_center_settings_schema.h"
#include "dbus/bluetooth/bluetooth_settings_schema.h"
#include "lockscreen/lockscreen_settings_schema.h"
#include "pipewire/audio_settings_schema.h"
#include "security/storage_settings_schema.h"
#include "system/system_settings_schema.h"
#include "system/brightness_settings_schema.h"
#include "system/location_settings_schema.h"
#include "system/night_light_settings_schema.h"
#include "system/weather_settings_schema.h"
#include "desktop_icons/desktop_icons_settings_schema.h"
#include "dock/dock_settings_schema.h"
#include "idle/idle_settings_schema.h"
#include "hooks/hook_settings_schema.h"
#include "notes/notes_settings_schema.h"
#include "launcher/launcher_settings_schema.h"
#include "notification/notification_settings_schema.h"
#include "scripting/plugins_config.h"
#include "session/session_settings_schema.h"
#include "shell/bar/bar_widget_feature.h"
#include "shell/desktop/desktop_widget_features.h"
#include "shell/hot_corners/hot_corners_settings_schema.h"
#include "shell/osd/osd_settings_schema.h"
#include "shell/osk/osk_settings_schema.h"
#include "shell/switcher/window_switcher_settings_schema.h"
#include "wallpaper/wallpaper_settings_schema.h"
#include "widgets/plugin_setting_specs.h"

#include <array>

namespace andromeda::config {

  std::span<const FeatureSettings* const> featureSettings() {
    // Root features stand in the order of the written file, those of [shell] in the order of its tables.
    static const std::array features{
        &barFeatureSettings(),
        &settings::barWidgetsFeature(),
        &storageFeatureSettings(),
        &panelFeatureSettings(),
        &launcherFeatureSettings(),
        &windowSwitcherFeatureSettings(),
        &mprisFeatureSettings(),
        &screenshotFeatureSettings(),
        &pictureTextFeatureSettings(),
        &sessionFeatureSettings(),
        &greeterSyncFeatureSettings(),
        &accessibilityFeatureSettings(),
        &wallpaperFeatureSettings(),
        &themeFeatureSettings(),
        &lockscreenFeatureSettings(),
        &notificationFeatureSettings(),
        &osdFeatureSettings(),
        &systemFeatureSettings(),
        &weatherFeatureSettings(),
        &calendarFeatureSettings(),
        &notesFeatureSettings(),
        &audioFeatureSettings(),
        &brightnessFeatureSettings(),
        &batteryFeatureSettings(),
        &bluetoothFeatureSettings(),
        &nightLightFeatureSettings(),
        &locationFeatureSettings(),
        &idleFeatureSettings(),
        &dockFeatureSettings(),
        &desktopIconsFeatureSettings(),
        &hotCornersFeatureSettings(),
        &onScreenKeyboardFeatureSettings(),
        &controlCenterFeatureSettings(),
        &scripting::pluginsFeature(),
        &settings::pluginSettingsFeature(),
        &hooksFeatureSettings(),
        &desktop_settings::desktopWidgetsFeature(),
        &desktop_settings::lockscreenWidgetsFeature(),
    };
    return features;
  }

} // namespace andromeda::config
