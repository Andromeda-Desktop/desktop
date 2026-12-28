#pragma once

struct Config;

// [audio]
struct AudioConfig {
  bool enableOverdrive = false;
  bool enableSounds = true;
  bool enableVolumeSounds = true;
  bool enableNotificationSounds = true;
  bool enableScreenshotSounds = true;
  float soundVolume = 0.5F;
  bool autoSwitchHdmi = true;

  bool operator==(const AudioConfig&) const = default;
};

// Normalized volume ceiling: overdrive raises it to 150%.
[[nodiscard]] inline float maxAudioVolume(const AudioConfig& audio) noexcept {
  return audio.enableOverdrive ? 1.5F : 1.0F;
}

// The audio settings in a loaded config. A reload or a write of any setting ends the reference: do not store it.
[[nodiscard]] const AudioConfig& audioSettings(const Config& config);
