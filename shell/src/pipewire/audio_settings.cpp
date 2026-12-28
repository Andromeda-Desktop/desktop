#include "pipewire/audio_settings.h"

#include "config/config_types.h"
#include "config/schema/ranges.h"
#include "pipewire/audio_settings_schema.h"

#include <string_view>

using namespace andromeda::config::schema;

const AudioConfig& audioSettings(const Config& config) { return config.features.get<AudioConfig>(); }

const Schema<AudioConfig>& audioSettingsSchema() {
  const auto sound = [](std::string_view label) {
    return RowSpec{.section = "services", .group = "audio", .label = label, .tags = "sound"};
  };
  static const Schema<AudioConfig> s = {
      field(
          &AudioConfig::enableOverdrive, "enable_overdrive",
          RowSpec{.section = "services", .group = "audio", .label = "services.audio-overdrive", .tags = "volume"}
      ),
      field(
          &AudioConfig::enableSounds, "enable_sounds",
          RowSpec{.section = "services", .group = "audio", .label = "services.shell-sounds", .tags = "sound"}
      ),
      field(&AudioConfig::enableVolumeSounds, "enable_volume_sounds", sound("services.volume-sounds")),
      field(
          &AudioConfig::enableNotificationSounds, "enable_notification_sounds", sound("services.notification-sounds")
      ),
      field(&AudioConfig::enableScreenshotSounds, "enable_screenshot_sounds", sound("services.screenshot-sounds")),
      field(
          &AudioConfig::soundVolume, "sound_volume", kUnitRange,
          RowSpec{
              .kind = RowSpec::Kind::Slider,
              .section = "services",
              .group = "audio",
              .label = "services.sound-volume",
              .tags = "sound",
          }
      ),
      field(
          &AudioConfig::autoSwitchHdmi, "auto_switch_hdmi",
          RowSpec{
              .section = "services",
              .group = "audio",
              .label = "services.audio-hdmi-switch",
              .tags = "device-desktop",
          }
      ),
  };
  return s;
}

const andromeda::config::FeatureSettings& audioFeatureSettings() {
  static const andromeda::config::FeatureSettings feature = andromeda::config::declareSettings<AudioConfig>(
      andromeda::config::RootPlace::AfterStore, "audio", audioSettingsSchema()
  );
  return feature;
}
