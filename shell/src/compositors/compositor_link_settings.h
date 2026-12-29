#pragma once

struct Config;
namespace andromeda::config {
  struct FeatureSettings;
}

// What the shell does together with the compositor: `andromeda_audio_provider_enabled` and
// `andromeda_overview_close_on_launch_enabled` of [shell].
struct CompositorLinkSettings {
  bool audioProvider = false;
  bool overviewClosesOnLaunch = false;

  bool operator==(const CompositorLinkSettings&) const = default;
};

// The settings in a loaded config. A reload or a write of any setting ends the reference: do not store it.
[[nodiscard]] const CompositorLinkSettings& compositorLinkSettings(const Config& config);
[[nodiscard]] const andromeda::config::FeatureSettings& compositorLinkFeatureSettings();
