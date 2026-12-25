#pragma once

#include "render/scene/node.h"
#include "ui/builders.h"
#include "ui/style.h"

#include <functional>
#include <memory>
#include <string>

// What both windows of Notes build the same way.
namespace notes {

  [[nodiscard]] inline std::unique_ptr<Button> iconButton(const char* glyph, std::string tooltip, float scale,
                                                          std::function<void()> click) {
    const float side = Tokens::sizeControlM * scale;
    return ui::button({.glyph = std::string(glyph),
                       .glyphSize = Tokens::sizeSymbol * scale,
                       .variant = ButtonVariant::Ghost,
                       .tooltip = std::move(tooltip),
                       .padding = 0.0F,
                       .radius = Style::scaledRadiusMd(scale),
                       .width = side,
                       .height = side,
                       .onClick = std::move(click)});
  }

  [[nodiscard]] inline bool inside(const Node* node, const Node* ancestor) {
    for (; node != nullptr; node = node->parent()) {
      if (node == ancestor) {
        return true;
      }
    }
    return false;
  }

} // namespace notes
