#include "shell/group_card.h"

#include "ui/builders.h"
#include "ui/controls/flex.h"
#include "ui/controls/label.h"
#include "ui/style.h"

#include <cstddef>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace group_card {

  Flex* add(Flex& parent, std::string_view caption, const Look& look, float scale) {
    Flex* bodyRaw = nullptr;
    auto group = ui::column({.align = FlexAlign::Stretch, .gap = Style::spaceSm * scale});
    if (!caption.empty()) {
      auto captionRow = ui::column({.align = FlexAlign::Stretch});
      // As pieces::heading stands over a group of pieces.
      captionRow->setPadding(Tokens::spaceP12 * scale, 0.0F, 0.0F, 0.0F);
      captionRow->addChild(ui::label({
          .text = std::string(caption),
          .fontSize = Style::fontSizeCaption * scale,
          .fontWeight = FontWeight::SemiBold,
          .color = colorSpecFromRole(ColorRole::Label2),
      }));
      group->addChild(std::move(captionRow));
    }
    group->addChild(
        ui::column({
            .out = &bodyRaw,
            .align = FlexAlign::Stretch,
            .gap = 0.0F,
            .configure = [&look, scale](Flex& container) {
              container.setFill(look.fill);
              container.setBorder(look.border, kBorderWidth * scale);
              container.setRadius(Style::scaledRadiusLg(scale));
              container.setPadding(Style::spaceXs * scale, Style::spaceLg * scale);
            },
        })
    );
    parent.addChild(std::move(group));
    return bodyRaw;
  }

  void addRowSeparators(Flex& body, float scale) {
    // Only between shown rows. The card's own background rect is a child too; a separator after it draws a line
    // on the card's top edge.
    std::vector<std::size_t> shown;
    for (std::size_t index = 0; index < body.children().size(); ++index) {
      const auto& child = body.children()[index];
      if (child->visible() && child->participatesInLayout()) {
        shown.push_back(index);
      }
    }
    for (std::size_t k = shown.size(); k > 1; --k) {
      auto separator =
          ui::separator({.thickness = kRowSeparatorThickness * scale, .spacing = 0.0F, .gradientEdges = false});
      separator->setEndOutset(Style::spaceLg * scale);
      body.insertChildAt(shown[k - 1], std::move(separator));
    }
  }

} // namespace group_card
