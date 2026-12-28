#pragma once

#include <optional>

namespace andromeda {

  // The layer-shell layers a `[[layer_rule]]` can select with `match.layer`.
  enum class LayerShellLayer {
    Background,
    Bottom,
    Top,
    Overlay,
  };

  struct ResolvedLayerRule {
    std::optional<bool> blur;
    std::optional<bool> blurPopups;
    std::optional<double> ignoreAlpha;
    std::optional<bool> optimized;
    bool operator==(const ResolvedLayerRule&) const = default;
  };

} // namespace andromeda
