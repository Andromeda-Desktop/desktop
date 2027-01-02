#pragma once

#include "ui/controls/label.h"

#include <cstddef>
#include <string_view>

// Shows the newest lines of `body` that fit into the label's line limit at its width: a chat's text grows at its end.
// Returns true when older lines were left out. The label cuts at its limit, so its height never tells that.
inline bool showNewestLines(Label& label, std::string_view body, Renderer& renderer) {
  std::size_t fit = std::string_view::npos;
  for (std::size_t cut = body.size(); cut > 0;) {
    const std::size_t nl = body.rfind('\n', cut - 1);
    const std::size_t start = nl == std::string_view::npos ? 0 : nl + 1;
    label.setText(body.substr(start));
    label.layout(renderer);
    if (fit != std::string_view::npos && label.ellipsized()) {
      break;
    }
    fit = start;
    if (nl == std::string_view::npos) {
      break;
    }
    cut = nl;
  }
  fit = fit == std::string_view::npos ? 0 : fit;
  label.setText(body.substr(fit));
  return fit > 0;
}
