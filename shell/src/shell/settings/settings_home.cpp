#include "shell/settings/settings_home.h"

#include "i18n/i18n.h"
#include "shell/settings/settings_pages.h"
#include "shell/settings/settings_selection_style.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/roving_list_nav.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace settings {
  namespace {

    std::unique_ptr<Flex> groupPicture(PageGroup group, const HomePictureContext& ctx) {
      switch (group) {
      case PageGroup::Desktop:
        return homeDesktopPicture(ctx);
      case PageGroup::Devices:
        return homeDevicesPicture(ctx);
      case PageGroup::Connections:
        return homeConnectionsPicture(ctx);
      case PageGroup::WindowsAndApps:
        return homeWindowsPicture(ctx);
      case PageGroup::Computer:
        break;
      }
      return homeComputerPicture(ctx);
    }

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
        RovingListNavHost& column, HomePlace place, const SettingsHomeContext& ctx, float width, float height, bool icon
    ) {
      const float scale = ctx.scale;
      const float padding = metrics::kHomeRowPaddingH * scale;
      const float toggle = place.on.has_value() ? (Tokens::componentToggleWidth + Tokens::spaceP8) * scale : 0.0F;
      const float symbol = icon ? (Tokens::sizeSymbolL + Tokens::spaceP12) * scale : 0.0F;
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
      if (icon) {
        button->addChild(
            ui::glyph({
                .glyph = std::string(place.page->glyph),
                .glyphSize = Tokens::sizeSymbolL * scale,
                .color = colorSpecFromRole(ColorRole::Label2),
                .width = Tokens::sizeSymbolL * scale,
                .height = Tokens::sizeSymbolL * scale,
            })
        );
      }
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
    using metrics::HomeLayout;
    const float scale = ctx.scale;
    const bool list = ctx.layout == HomeLayout::List;
    const bool icons = ctx.layout != HomeLayout::NarrowColumns;
    const float gap =
        (ctx.layout == HomeLayout::Columns ? metrics::kHomeColumnGap : metrics::kHomeColumnGapNarrow) * scale;
    const float padding = metrics::kHomeRowPaddingH * scale;
    const auto count = static_cast<float>(std::max<std::size_t>(ctx.groups.size(), 1));
    const float width = list ? ctx.width * scale : std::floor((ctx.width * scale - gap * (count - 1.0F)) / count);
    ctx.picture.width = width;
    ctx.picture.open = ctx.open;

    std::size_t rows = 1;
    for (const auto& group : ctx.groups) {
      rows = std::max(rows, group.places.size());
    }
    const auto air = metrics::homeAirFor(ctx.height, width / scale * kHomePictureHeight / kHomePictureWidth, rows);
    const float rowHeight = metrics::kHomeRowHeight + (list ? 0.0F : air.row);

    auto grid = list ? ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP24 * scale})
                     : ui::row({.align = FlexAlign::Start, .gap = gap - padding - padding});
    for (auto& group : ctx.groups) {
      // A row's highlight reaches past the column on both sides, so its symbol stands on the column's edge.
      auto block = ui::column({.align = FlexAlign::Start, .width = width + padding + padding});
      if (!list) {
        auto picture = ui::row({.align = FlexAlign::Start});
        picture->setPadding(air.gap * scale, padding, 0.0F, padding);
        picture->addChild(groupPicture(group.group, ctx.picture));
        block->addChild(std::move(picture));
      }
      auto title = ui::column({.align = FlexAlign::Start});
      title->setPadding(
          (list ? 0.0F : metrics::kHomeTitleGapAbove + air.gap) * scale, padding,
          (metrics::kHomeTitleGapBelow + (list ? 0.0F : air.gap)) * scale, padding
      );
      title->addChild(line(
          i18n::tr(settingsPageGroupLabelKey(group.group)), Tokens::typeTitle2.size * scale, FontWeight::SemiBold,
          ColorRole::Label1
      ));
      block->addChild(std::move(title));

      auto column = makeColumn(group, ctx);
      column->setMinWidth(width + padding + padding);
      for (auto& place : group.places) {
        addPlace(*column, std::move(place), ctx, width, rowHeight, icons);
      }
      if (ctx.outColumns != nullptr) {
        ctx.outColumns->push_back(column.get());
      }
      block->addChild(std::move(column));
      grid->addChild(std::move(block));
    }
    content.addChild(std::move(grid));
  }

} // namespace settings
