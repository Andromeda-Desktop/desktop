#pragma once

#include <string>

struct Config;
namespace andromeda::config {
  struct FeatureSettings;
}

// `panel_anchor_bar` of [shell]: the name of the bar that panels attach to when opened without a source bar (IPC,
// shortcuts, dock). Empty keeps per-source resolution (widget click bar, else first enabled bar).
struct PanelAnchorSettings {
  std::string bar;

  bool operator==(const PanelAnchorSettings&) const = default;
};

// The bar's name in a loaded config. A reload or a write of any setting ends the reference: do not store it.
[[nodiscard]] const std::string& panelAnchorBar(const Config& config);
[[nodiscard]] const andromeda::config::FeatureSettings& panelAnchorFeatureSettings();
