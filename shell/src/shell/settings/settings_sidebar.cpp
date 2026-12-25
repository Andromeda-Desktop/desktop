#include "shell/settings/settings_sidebar.h"

#include "i18n/i18n.h"
#include "shell/settings/settings_pages.h"
#include "shell/settings/settings_selection_style.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/roving_list_nav.h"
#include "ui/controls/scroll_view.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>

namespace settings {
  namespace {

    // Between two groups of names.
    class GroupGap final : public Flex {};

    std::unique_ptr<Button> makePageRow(
        const SettingsPage& page, const std::string& badge, bool selected, float scale, std::function<void()> open
    ) {
      const SelectionStyle style = selectionStyle();
      return ui::button({
          .text = i18n::tr(settingsPageLabelKey(page)),
          .fontSize = Style::fontSizeBody * scale,
          .contentAlign = ButtonContentAlign::Start,
          .variant = ButtonVariant::Tab,
          .customPalette = selected ? std::optional{selectedRowPalette(style.rowFill, style.rowLabel)} : std::nullopt,
          .minHeight = metrics::kNavRowHeight * scale,
          .paddingV = 0.0F,
          .paddingH = metrics::kNavRowPaddingH * scale,
          .gap = metrics::kNavRowGap * scale,
          .radius = Style::scaledRadiusMd(scale),
          .onClick = std::move(open),
          .configure = [&](Button& row) {
            row.setTabStop(false);
            row.label()->setFontWeight(FontWeight::Medium);
            row.insertChildAt(
                0,
                ui::glyph({
                    .glyph = std::string(page.glyph),
                    .glyphSize = Tokens::sizeSymbol * scale,
                    .color = selected ? style.tileGlyph : frameColors().tileGlyph,
                })
            );
            if (!badge.empty()) {
              row.addChild(ui::spacer());
              row.addChild(
                  ui::label({
                      .text = badge,
                      .fontSize = Style::fontSizeCaption * scale,
                      .color = colorSpecFromRole(ColorRole::Label2),
                  })
              );
            }
          },
      });
    }

  } // namespace

  SidebarRows sidebarRows(std::size_t names, std::size_t groups, float height) {
    const SidebarRows full{.row = metrics::kNavRowHeight, .gap = metrics::kSidebarGroupGap};
    const auto rows = static_cast<float>(names);
    const auto gaps = static_cast<float>(groups > 0 ? groups - 1 : 0);
    const float need = rows * full.row + gaps * full.gap;
    if (names == 0 || height >= need) {
      return full;
    }
    const float gap = std::max(full.gap * height / need, full.gap / 2.0F);
    return {.row = std::max(std::floor((height - gaps * gap) / rows), metrics::kNavRowTight), .gap = gap};
  }

  void fitSettingsSidebar(ScrollView& sidebar, float height, float scale) {
    const auto& lists = sidebar.content()->children();
    if (lists.empty()) {
      return;
    }
    const auto& children = lists.front()->children();
    const auto isName = [](const auto& child) { return dynamic_cast<const Button*>(child.get()) != nullptr; };
    const auto isGap = [](const auto& child) { return dynamic_cast<const GroupGap*>(child.get()) != nullptr; };
    const SidebarRows rows = sidebarRows(
        static_cast<std::size_t>(std::ranges::count_if(children, isName)),
        static_cast<std::size_t>(std::ranges::count_if(children, isGap)) + 1, height / scale
    );
    for (const auto& child : children) {
      if (auto* name = dynamic_cast<Button*>(child.get()); name != nullptr) {
        name->setMinHeight(rows.row * scale);
      } else if (auto* gap = dynamic_cast<GroupGap*>(child.get()); gap != nullptr) {
        gap->setMinHeight(rows.gap * scale);
      }
    }
  }

  std::unique_ptr<Node> buildSettingsSidebar(SettingsSidebarContext ctx) {
    const float scale = ctx.scale;
    auto list = std::make_unique<RovingListNavHost>(RovingListNavController::Options{
        .axis = RovingListNavAxis::Vertical,
        .mode = RovingListNavMode::Roving,
        .keepItemsInTabOrder = false,
        .scrollIntoView = std::move(ctx.scrollIntoView),
        .syncIndexFromSelection = {},
    });
    list->setTabFocusKey("settings.sidebar");
    list->setDirection(FlexDirection::Vertical);
    list->setAlign(FlexAlign::Stretch);

    const SettingsPage* previous = nullptr;
    for (const SettingsPage* page : ctx.pages) {
      if (previous != nullptr && previous->group != page->group) {
        auto gap = std::make_unique<GroupGap>();
        gap->setMinHeight(metrics::kSidebarGroupGap * scale);
        list->addChild(std::move(gap));
      }
      previous = page;
      const bool selected = page->id == ctx.selected;
      const auto open = [open = ctx.open, id = std::string(page->id)] { open(id); };
      auto row = makePageRow(*page, ctx.badge ? ctx.badge(*page) : std::string{}, selected, scale, open);
      list->registerItem(row.get(), open);
      if (selected && ctx.outSelected != nullptr) {
        *ctx.outSelected = row.get();
      }
      list->addChild(std::move(row));
    }

    auto scroll = ui::scrollView({
        .out = ctx.outScroll,
        .state = &ctx.scrollState,
        .contentScale = scale,
        .scrollbarVisible = true,
        .scrollbarAutoHide = true,
        .viewportPaddingH = Tokens::componentWindowCardGap * scale,
        .viewportPaddingV = 0.0F,
        .width = metrics::kSidebarWidth * scale,
        .configure = [](ScrollView& view) {
          view.clearFill();
          view.clearBorder();
        },
    });
    scroll->content()->setDirection(FlexDirection::Vertical);
    scroll->content()->setAlign(FlexAlign::Stretch);
    scroll->content()->addChild(std::move(list));
    return scroll;
  }

} // namespace settings
