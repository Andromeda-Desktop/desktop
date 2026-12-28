#pragma once

struct Config;
namespace andromeda::config {
  struct FeatureSettings;
}

// `offline_mode` of [shell].
struct OfflineSettings {
  bool offline = false;

  bool operator==(const OfflineSettings&) const = default;
};

// Whether the shell makes no request to the internet.
[[nodiscard]] bool offlineMode(const Config& config);
[[nodiscard]] const andromeda::config::FeatureSettings& offlineFeatureSettings();
