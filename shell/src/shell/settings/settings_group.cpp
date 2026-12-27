#include "shell/settings/settings_group.h"

#include "render/scene/accessible.h"

#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_selection_style.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/label.h"
#include "ui/style.h"

#include <optional>
#include <algorithm>
#include <utility>
#include <vector>

namespace settings::group {

  std::unique_ptr<Flex> card(float scale) {
    auto out = ui::column(
        {.align = FlexAlign::Stretch,
         .fill = colorSpecFromRole(ColorRole::Fill1),
         .radius = Style::scaledRadius(metrics::kGroupRadius, scale),
         .fillWidth = true}
    );
    out->setPadding(0.0F, metrics::kGroupPaddingH * scale);
    return out;
  }

  std::unique_ptr<Flex> name(std::string title, float scale, std::unique_ptr<Node> trailing) {
    auto name = ui::row({.align = FlexAlign::Center,
                         .gap = Tokens::spaceP12 * scale,
                         .minHeight = Tokens::sizeControlM * scale,
                         .fillWidth = true});
    name->setPadding(0.0F, Tokens::spaceP4 * scale);
    name->addChild(
        ui::label({
            .text = std::move(title),
            .fontSize = Style::fontSizeBody * scale,
            .fontWeight = FontWeight::SemiBold,
            .color = colorSpecFromRole(ColorRole::Label2),
            .maxLines = 1,
            .ellipsize = TextEllipsize::End,
            .flexGrow = 1.0F,
        })
    );
    if (trailing != nullptr) {
      name->addChild(std::move(trailing));
    }
    return name;
  }

  Flex& add(Flex& content, std::string title, float scale, std::unique_ptr<Node> trailing) {
    auto group = ui::column({.align = FlexAlign::Stretch, .gap = metrics::kGroupNameGap * scale});
    group->addChild(name(std::move(title), scale, std::move(trailing)));
    auto rows = card(scale);
    Flex& out = *rows;
    group->addChild(std::move(rows));
    content.addChild(std::move(group));
    return out;
  }

  std::unique_ptr<Node> more(std::string text, std::string name, float scale, std::function<void()> open) {
    return ui::button({
        .text = std::move(text),
        .glyph = Style::rtl() ? "chevron-left" : "chevron-right",
        .fontSize = Style::fontSizeBody * scale,
        .glyphSize = Tokens::sizeSymbolInline * scale,
        .variant = ButtonVariant::Ghost,
        .minHeight = Tokens::sizeControlM * scale,
        .paddingV = 0.0F,
        .paddingH = Tokens::spaceP8 * scale,
        .gap = Tokens::spaceP8 * scale,
        .radius = Style::scaledRadiusMd(scale),
        .onClick = std::move(open),
        .configure = [&](Button& button) {
          button.setGlyphTrailing(true);
          button.label()->setColor(colorSpecFromRole(ColorRole::Label2));
          button.setAccessible({.role = AccessibleRole::Button, .name = std::move(name), .actionName = "press"});
        },
    });
  }

  std::unique_ptr<Flex> row(std::string title, std::unique_ptr<Node> control, float scale, std::string subtitle) {
    auto out = SettingsControlFactory::makeRow(title, std::move(control), scale, subtitle);
    out->setMinHeight(metrics::kGroupRowHeight * scale);
    out->setRadius(Style::scaledRadiusMd(scale));
    return out;
  }

  std::unique_ptr<Flex>
  link(std::string title, std::string value, float scale, std::function<void()> open, std::string glyph) {
    auto out = page_rows::row(scale);
    out->setMinHeight(metrics::kGroupRowHeight * scale);
    out->setRadius(Style::scaledRadiusMd(scale));
    if (!glyph.empty()) {
      out->addChild(page_rows::symbol(glyph, Tokens::sizeSymbol * scale, ColorRole::Label2));
    }
    out->addChild(page_rows::title(title, scale));
    if (!value.empty()) {
      out->addChild(page_rows::valueText(std::move(value), scale));
    }
    out->addChild(page_rows::chevronButton(std::move(title), scale, std::move(open)));
    return out;
  }

  namespace {

    bool isRow(const std::unique_ptr<Node>& child) { return child->visible() && child->participatesInLayout(); }

  } // namespace

  bool hasRows(const Flex& card) { return std::ranges::any_of(card.children(), isRow); }

  void rule(Flex& card, float scale) {
    std::vector<std::size_t> rows;
    for (std::size_t i = 0; i < card.children().size(); ++i) {
      if (isRow(card.children()[i])) {
        rows.push_back(i);
      }
    }
    for (std::size_t k = rows.size(); k > 1; --k) {
      card.insertChildAt(
          rows[k - 1],
          ui::separator(
              {.thickness = metrics::kRowSeparatorThickness * scale, .spacing = 0.0F, .gradientEdges = false}
          )
      );
    }
  }

} // namespace settings::group

namespace settings::group {

  std::unique_ptr<Node> button(
      std::string text, ButtonVariant variant, float scale, std::function<void()> press, std::string glyph
  ) {
    return ui::button({
        .text = std::move(text),
        .glyph = glyph.empty() ? std::nullopt : std::optional(std::move(glyph)),
        .fontSize = Style::fontSizeBody * scale,
        .glyphSize = Tokens::sizeSymbolInline * scale,
        .variant = variant,
        .minHeight = Tokens::sizeControlM * scale,
        .paddingV = 0.0F,
        .paddingH = Tokens::spaceP12 * scale,
        .gap = Tokens::spaceP8 * scale,
        .radius = Style::scaledRadiusMd(scale),
        .onClick = std::move(press),
    });
  }

  Flex& feature(Flex& content, Feature feature, float scale) {
    constexpr float kDisc = 56.0F;
    auto rows = card(scale);
    Flex& out = *rows;
    auto top = ui::row({.align = FlexAlign::Center,
                        .gap = Tokens::spaceP16 * scale,
                        .minHeight = 96.0F * scale,
                        .fillWidth = true});
    top->addChild(ui::row(
        {.align = FlexAlign::Center,
         .justify = FlexJustify::Center,
         .fill = colorSpecFromRole(feature.on ? ColorRole::Accent : ColorRole::Fill2),
         .radius = kDisc * 0.5F * scale,
         .width = kDisc * scale,
         .height = kDisc * scale},
        page_rows::symbol(feature.glyph, Tokens::spaceP24 * scale, feature.on ? ColorRole::OnAccent : ColorRole::Label2)
    ));
    auto text = ui::column({.align = FlexAlign::Start, .flexGrow = 1.0F});
    text->addChild(ui::label({
        .text = std::move(feature.title),
        .fontSize = Tokens::typeTitle3.size * scale,
        .fontWeight = FontWeight::SemiBold,
        .color = colorSpecFromRole(ColorRole::Label1),
        .maxLines = 1,
        .ellipsize = TextEllipsize::End,
    }));
    if (!feature.status.empty()) {
      auto line = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale});
      if (!feature.statusGlyph.empty()) {
        line->addChild(page_rows::symbol(feature.statusGlyph, Tokens::sizeSymbolInline * scale, feature.statusRole));
      }
      line->addChild(ui::label({
          .text = std::move(feature.status),
          .fontSize = Style::fontSizeBody * scale,
          .color = colorSpecFromRole(feature.statusRole),
          .maxLines = 2,
      }));
      if (!feature.statusRest.empty()) {
        line->addChild(ui::label({
            .text = std::move(feature.statusRest),
            .fontSize = Style::fontSizeBody * scale,
            .color = colorSpecFromRole(ColorRole::Label2),
            .maxLines = 2,
        }));
      }
      text->addChild(std::move(line));
    }
    top->addChild(std::move(text));
    for (auto& action : feature.actions) {
      top->addChild(std::move(action));
    }
    rows->addChild(std::move(top));
    content.addChild(std::move(rows));
    return out;
  }

} // namespace settings::group
