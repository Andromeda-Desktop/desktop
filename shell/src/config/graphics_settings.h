#pragma once

struct Config;
namespace andromeda::config {
  struct FeatureSettings;
}

// `shared_gl_context` and `disable_mipmaps` of [shell], read once at the start.
struct GraphicsSettings {
  bool sharedGlContext = true;
  bool disableMipmaps = false;

  bool operator==(const GraphicsSettings&) const = default;
};

// The settings in a loaded config. A reload or a write of any setting ends the reference: do not store it.
[[nodiscard]] const GraphicsSettings& graphicsSettings(const Config& config);
[[nodiscard]] const andromeda::config::FeatureSettings& graphicsFeatureSettings();
