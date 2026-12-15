#include "text_card.h"

#include "design_tokens.h"
#include "i18n/i18n.h"
#include "ui/builders.h"
#include "ui/controls/flex.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace preview {
  std::unique_ptr<Node> TextCard::build(float width, float height, float scale, const char* domain) const {
    const float pad = Tokens::spaceP8 * scale;
    const float line = Tokens::spaceP16 * scale;
    const float inner = std::max(1.0F, width - pad * 2.0F);
    auto card = ui::column({.align = FlexAlign::Stretch, .padding = pad,
                            .fill = colorSpecFromRole(ColorRole::View),
                            .radius = Style::scaledRadius(Tokens::radiusR12, scale),
                            .clipChildren = true, .width = width, .height = height});
    const auto capacity = static_cast<std::size_t>(std::max(1.0F, std::floor((height - pad * 2.0F) / line)));
    const bool footer = table() && capacity > 1 && (more || truncated || rows.size() > capacity);
    const auto visible = std::min(rows.size(), capacity - (footer ? 1U : 0U));
    std::size_t cols = 1;
    for (const auto& row : rows) {
      cols = std::max(cols, row.size());
    }
    const float cell = inner / static_cast<float>(cols);
    const auto fade = [scale](Flex& parent, float w, float h, GradientDirection axis) {
      const bool side = axis == GradientDirection::Horizontal;
      const float length = std::min(Tokens::spaceP24 * scale, side ? w : h);
      auto end = ui::column({.width = side ? length : w, .height = side ? h : length, .participatesInLayout = false});
      end->setPosition(side ? w - length : 0.0F, side ? 0.0F : h - length);
      const auto stop = [](float a) { return GradientStop{a, colorForRole(ColorRole::View, a)}; };
      end->setFillGradient(axis, {stop(0.0F), stop(0.33F), stop(0.67F), stop(1.0F)});
      parent.addChild(std::move(end));
    };
    for (std::size_t i = 0; i < visible; ++i) {
      auto lineBox = ui::row({.align = FlexAlign::Center, .clipChildren = true, .width = inner, .height = line});
      if (code()) {
        lineBox->addChild(ui::label({.text = std::to_string(i + 1), .fontSize = Style::fontSizeCaption * scale,
                                     .fontFamily = "monospace", .color = colorSpecFromRole(ColorRole::Label3),
                                     .width = Tokens::spaceP24 * scale}));
      }
      std::size_t n = 0;
      for (const auto& run : rows[i]) {
        const bool strong = run.ink == Ink::Heading || run.ink == Ink::Emphasis || run.ink == Ink::Header;
        const bool number = run.ink == Ink::Numeric;
        const auto role = run.ink == Ink::Keyword ? ColorRole::TermMagenta
            : run.ink == Ink::String ? ColorRole::TermGreen
            : run.ink == Ink::Comment ? ColorRole::Label3 : ColorRole::Label1;
        auto label = ui::label({.text = run.text,
                                .fontSize = (run.ink == Ink::Heading ? Style::fontSizeBody : Style::fontSizeCaption) * scale,
                                .fontWeight = strong ? FontWeight::SemiBold : FontWeight::Medium,
                                .color = colorSpecFromRole(role), .maxLines = 1,
                                .textAlign = number ? TextAlign::End : TextAlign::Start});
        if (code()) {
          label->setFontFamily("monospace");
        }
        if (table()) {
          label->setMinWidth(cell);
          label->setMaxWidth(cell);
          label->setFontFeatures("tnum");
        }
        n += run.text.size();
        lineBox->addChild(std::move(label));
      }
      if (!table() && static_cast<float>(n + (code() ? 3 : 0)) * Tokens::spaceP8 * scale > inner) {
        fade(*lineBox, inner, line, GradientDirection::Horizontal);
      }
      card->addChild(std::move(lineBox));
    }
    if (footer) {
      const auto hidden = more + rows.size() - visible;
      const auto value = truncated ? i18n::tr(std::string(domain) + ".card-more")
          : i18n::trp(std::string(domain) + ".card-rows", hidden);
      card->addChild(ui::label({.text = value, .fontSize = Style::fontSizeCaption * scale,
                                .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1}));
    } else if (visible && (visible < rows.size() || more || truncated)) {
      fade(*card, width, pad + line * static_cast<float>(visible), GradientDirection::Vertical);
    }
    return card;
  }
} // namespace preview
