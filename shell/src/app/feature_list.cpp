#include "alerts/battery_settings_schema.h"
#include "auth/sign_in_settings.h"
#include "bar/bar_settings_schema.h"
#include "bar/panel_anchor_settings.h"
#include "clipboard/clipboard_settings.h"
#include "compositors/compositor_link_settings.h"
#include "config/app_icon_settings.h"
#include "config/graphics_settings.h"
#include "config/locale_settings.h"
#include "config/look_settings.h"
#include "config/setup_settings.h"
#include "config/shadow_settings_schema.h"
#include "net/offline_settings.h"
#include "system/app_launch_settings.h"
#include "system/automount_settings.h"
#include "system/screen_time_settings.h"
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
#include "shelf/shelf_settings_schema.h"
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
    // Root features stand in the order of the written file, those of [shell] in the order of its keys and tables.
    static const std::array features{
        &lookFeatureSettings(),
        &localeFeatureSettings(),
        &offlineFeatureSettings(),
        &panelAnchorFeatureSettings(),
        &setupFeatureSettings(),
        &compositorLinkFeatureSettings(),
        &signInFeatureSettings(),
        &automountFeatureSettings(),
        &appIconFeatureSettings(),
        &appLaunchFeatureSettings(),
        &clipboardFeatureSettings(),
        &screenTimeFeatureSettings(),
        &graphicsFeatureSettings(),
        &shadowFeatureSettings(),
        &barFeatureSettings(),
        &settings::barWidgetsFeature(),
        &storageFeatureSettings(),
        &panelFeatureSettings(),
        &launcherFeatureSettings(),
        &windowSwitcherFeatureSettings(),
        &shelfFeatureSettings(),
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
