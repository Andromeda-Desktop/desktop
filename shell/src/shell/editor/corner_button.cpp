#include "shell/editor/corner_button.h"

#include "design_tokens.h"
#include "render/core/renderer.h"
#include "render/scene/node.h"
#include "tokens/desktop_edit.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/glyph.h"
#include "ui/palette.h"

#include <cmath>
#include <memory>

namespace desktop_edit {

  namespace {

    constexpr Color kSymbol{32.0F / 255.0F, 36.0F / 255.0F, 46.0F / 255.0F, 1.0F};

    Box* addDisc(Node& parent, const desktop_widgets::WidgetBox& rect, const Color& colour) {
      auto* disc = static_cast<Box*>(parent.addChild(ui::box({})));
      disc->setPosition(rect.x, rect.y);
      disc->setSize(rect.width, rect.height);
      disc->setRadius(rect.width * 0.5F);
      disc->setFill(fixedColorSpec(colour));
      disc->setHitTestVisible(false);
      return disc;
    }

  } // namespace

  void drawCornerButton(
      Node& parent, Renderer& renderer, CornerButton button, const desktop_widgets::WidgetBox& rect, float scale,
      bool hovered
  ) {
    desktop_widgets::WidgetBox below = rect;
    below.y += scale;
    addDisc(parent, below, {0.0F, 0.0F, 0.0F, 0.4F})->setShadow(4.0F * scale, scale);
    addDisc(parent, rect, {1.0F, 1.0F, 1.0F, hovered ? 1.0F : 0.94F});
    auto* symbol = static_cast<Glyph*>(parent.addChild(std::make_unique<Glyph>()));
    symbol->setGlyph(button == CornerButton::Resize ? "arrows-diagonal-2" : "close");
    symbol->setGlyphSize(Tokens::componentDesktopEditCloseSymbol * scale);
    symbol->setColor(fixedColorSpec(kSymbol));
    symbol->setHitTestVisible(false);
    symbol->measure(renderer);
    symbol->setPosition(
        std::round(rect.x + (rect.width - symbol->width()) * 0.5F),
        std::round(rect.y + (rect.height - symbol->height()) * 0.5F)
    );
  }

} // namespace desktop_edit
