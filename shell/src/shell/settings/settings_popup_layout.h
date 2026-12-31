#pragma once

#include "ui/shadow_style.h"

#include <cstdint>
#include <utility>

namespace settings::popup_layout {

  [[nodiscard]] float preferredContentWidth(
      std::uint32_t parentWidth, float scale, float minLogical, float maxLogical, float parentFraction,
      float parentMarginLogical, const ShadowStyle&shadow
  );

  [[nodiscard]] std::pair<std::uint32_t, std::uint32_t>
  surfaceSizeForContent(float contentWidth, float contentHeight, const ShadowStyle&shadow);

} // namespace settings::popup_layout
