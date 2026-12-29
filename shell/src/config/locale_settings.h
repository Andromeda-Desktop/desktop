#pragma once

#include <string>

struct Config;
namespace andromeda::config {
  struct FeatureSettings;
}

// The language and how a time and a date are written: `lang`, `time_format` and `date_format` of [shell].
struct LocaleSettings {
  std::string lang; // empty = auto-detect from $LC_ALL/$LC_MESSAGES/$LANG
  std::string timeFormat = "{:%H:%M}";
  std::string dateFormat = "%A, %x";

  bool operator==(const LocaleSettings&) const = default;
};

// The settings in a loaded config. A reload or a write of any setting ends the reference: do not store it.
[[nodiscard]] const LocaleSettings& localeSettings(const Config& config);
[[nodiscard]] const andromeda::config::FeatureSettings& localeFeatureSettings();
