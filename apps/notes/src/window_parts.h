#pragma once

#include "platform/display.h"
#include "render/scene/node.h"
#include "ui/builders.h"
#include "ui/style.h"

#include <algorithm>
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

  // The clipboard holds a picture: a field of the page offers Paste for it.
  [[nodiscard]] inline bool clipboardHasPicture(Display& display) {
    return std::ranges::any_of(display.clipboardTypes(),
                               [](const std::string& type) { return type.starts_with("image/"); });
  }

} // namespace notes
