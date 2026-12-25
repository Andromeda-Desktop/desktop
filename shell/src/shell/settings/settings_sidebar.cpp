#include "shell/settings/settings_sidebar.h"

#include "i18n/i18n.h"
#include "shell/settings/settings_pages.h"
#include "shell/settings/settings_selection_style.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/roving_list_nav.h"
#include "ui/controls/scroll_view.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <optional>
#include <utility>

namespace settings {
  namespace {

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
        list->addChild(ui::row({.height = metrics::kSidebarGroupGap * scale}));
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
