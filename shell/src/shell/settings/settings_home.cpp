#include "shell/settings/settings_home.h"

#include "i18n/i18n.h"
#include "shell/settings/settings_pages.h"
#include "shell/settings/settings_selection_style.h"
#include "tokens/toggle.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/roving_list_nav.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <utility>

namespace settings {
  namespace {

    std::unique_ptr<Label> line(std::string text, float size, FontWeight weight, ColorRole role) {
      return ui::label({
          .text = std::move(text),
          .fontSize = size,
          .fontWeight = weight,
          .color = colorSpecFromRole(role),
          .maxLines = 1,
          .ellipsize = TextEllipsize::End,
      });
    }

    void addPlace(
        RovingListNavHost& column, HomePlace place, const SettingsHomeContext& ctx, float width, float height
    ) {
      const float scale = ctx.scale;
      const float padding = metrics::kHomeRowPaddingH * scale;
      const float toggle = place.on.has_value() ? (Tokens::componentToggleWidth + Tokens::spaceP8) * scale : 0.0F;
      const float symbol = (Tokens::sizeSymbolL + Tokens::spaceP12) * scale;
      const auto open = [open = ctx.open, page = std::string(place.page->id)] { open(page); };

      auto text =
          ui::column({.align = FlexAlign::Start, .gap = Tokens::spaceP2 * scale, .maxWidth = width - symbol - toggle});
      text->addChild(line(
          i18n::tr(settingsPageLabelKey(*place.page)), Style::fontSizeBody * scale, FontWeight::Medium,
          ColorRole::Label1
      ));
      if (!place.value.empty()) {
        auto value = line(std::move(place.value), Style::fontSizeCaption * scale, FontWeight::Normal, ColorRole::Label2);
        if (ctx.outValues != nullptr) {
          (*ctx.outValues)[place.page] = value.get();
        }
        text->addChild(std::move(value));
      }

      auto button = ui::button({
          .contentAlign = ButtonContentAlign::Start,
          .variant = ButtonVariant::Ghost,
          .customPalette = rovingRowPalette(),
          .minHeight = height * scale,
          .paddingV = 0.0F,
          .paddingH = padding,
          .gap = Tokens::spaceP12 * scale,
          .radius = Style::scaledRadiusMd(scale),
          .onClick = open,
          .configure = [](Button& row) { row.setTabStop(false); },
      });
      button->addChild(
          ui::glyph({
              .glyph = std::string(place.page->glyph),
              .glyphSize = Tokens::sizeSymbolL * scale,
              .color = colorSpecFromRole(ColorRole::Label2),
              .width = Tokens::sizeSymbolL * scale,
              .height = Tokens::sizeSymbolL * scale,
          })
      );
      button->addChild(std::move(text));
      column.registerItem(button.get(), open);
      if (!place.on.has_value()) {
        column.addChild(std::move(button));
        return;
      }
      button->setFlexGrow(1.0F);
      auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale});
      row->setPadding(0.0F, padding, 0.0F, 0.0F);
      row->addChild(std::move(button));
      row->addChild(ui::toggle({.checked = *place.on, .scale = scale, .onChange = std::move(place.setOn)}));
      column.addChild(std::move(row));
    }

    std::unique_ptr<RovingListNavHost> makeColumn(const HomeGroup& group, const SettingsHomeContext& ctx) {
      auto column = std::make_unique<RovingListNavHost>(RovingListNavController::Options{
          .axis = RovingListNavAxis::Vertical,
          .mode = RovingListNavMode::Roving,
          .keepItemsInTabOrder = false,
          .scrollIntoView = ctx.scrollIntoView,
          .syncIndexFromSelection = {},
      });
      column->setTabFocusKey("settings.home." + std::to_string(static_cast<int>(group.group)));
      column->setDirection(FlexDirection::Vertical);
      column->setAlign(FlexAlign::Stretch);
      return column;
    }

  } // namespace

  void addSettingsHome(Flex& content, SettingsHomeContext ctx) {
    const float scale = ctx.scale;
    const float padding = metrics::kHomeRowPaddingH * scale;
    const float width = ctx.width * scale;

    auto list = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP24 * scale});
    for (auto& group : ctx.groups) {
      // A row's highlight reaches past the column on both sides, so its symbol stands on the column's edge.
      auto block = ui::column({.align = FlexAlign::Start, .width = width + padding + padding});
      auto title = ui::column({.align = FlexAlign::Start});
      title->setPadding(0.0F, padding, metrics::kHomeTitleGapBelow * scale, padding);
      title->addChild(line(
          i18n::tr(settingsPageGroupLabelKey(group.group)), Tokens::typeTitle2.size * scale, FontWeight::SemiBold,
          ColorRole::Label1
      ));
      block->addChild(std::move(title));

      auto column = makeColumn(group, ctx);
      column->setMinWidth(width + padding + padding);
      for (auto& place : group.places) {
        addPlace(*column, std::move(place), ctx, width, metrics::kHomeRowHeight);
      }
      block->addChild(std::move(column));
      list->addChild(std::move(block));
    }
    content.addChild(std::move(list));
  }

} // namespace settings
