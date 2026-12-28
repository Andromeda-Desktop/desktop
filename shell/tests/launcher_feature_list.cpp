#include "alerts/battery_settings_schema.h"
#include "bar/bar_settings_schema.h"
#include "calendar/calendar_settings_schema.h"
#include "config/accessibility_settings_schema.h"
#include "config/feature_settings.h"
#include "config/theme_settings_schema.h"
#include "dbus/bluetooth/bluetooth_settings_schema.h"
#include "desktop_icons/desktop_icons_settings_schema.h"
#include "dock/dock_settings_schema.h"
#include "idle/idle_settings_schema.h"
#include "launcher/launcher_settings_schema.h"
#include "lockscreen/lockscreen_settings_schema.h"
#include "notes/notes_settings_schema.h"
#include "notification/notification_settings_schema.h"
#include "pipewire/audio_settings_schema.h"
#include "shell/osd/osd_settings_schema.h"
#include "shell/panel/panel_settings_schema.h"
#include "system/brightness_settings_schema.h"
#include "system/location_settings_schema.h"
#include "system/night_light_settings_schema.h"
#include "system/system_settings_schema.h"
#include "system/weather_settings_schema.h"

#include <array>

namespace andromeda::config {

  std::span<const FeatureSettings* const> featureSettings() {
    // A table follows another one in the root table, so the list holds each chain back to a table of the store.
    static const std::array features{
        &barFeatureSettings(),
        &panelFeatureSettings(),
        &launcherFeatureSettings(),
        &idleFeatureSettings(),
        &dockFeatureSettings(),
        &desktopIconsFeatureSettings(),
        &lockscreenFeatureSettings(),
        &accessibilityFeatureSettings(),
        &themeFeatureSettings(),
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
    };
    return features;
  }

} // namespace andromeda::config
