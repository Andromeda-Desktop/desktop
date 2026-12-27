#include "shell/settings/settings_sidebar.h"

#include "i18n/i18n.h"
#include "render/core/renderer.h"
#include "shell/settings/settings_pages.h"
#include "shell/settings/settings_selection_style.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/image.h"
#include "util/string_utils.h"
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
          .customPalette = selected ? std::optional{selectedRowPalette(style.navFill, style.rowLabel)} : std::nullopt,
          .minHeight = metrics::kSidebarRowHeight * scale,
          .paddingV = 0.0F,
          .paddingH = metrics::kSidebarRowPaddingH * scale,
          .gap = metrics::kSidebarRowGap * scale,
          .radius = Style::scaledRadius(metrics::kSidebarRowRadius, scale),
          .onClick = std::move(open),
          .configure = [&](Button& row) {
            row.setTabStop(false);
            row.label()->setFontWeight(selected ? FontWeight::SemiBold : FontWeight::Medium);
            row.insertChildAt(
                0,
                ui::glyph({
                    .glyph = std::string(page.glyph),
                    .glyphSize = Tokens::sizeSymbol * scale,
                    .color = colorSpecFromRole(ColorRole::Label1),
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

    std::unique_ptr<Node> avatarCircle(const SettingsSidebarContext& ctx) {
      const float size = metrics::kSidebarAvatar * ctx.scale;
      if (ctx.renderer != nullptr && !ctx.avatar.empty()) {
        Image* image = nullptr;
        auto node = ui::image(
            {.out = &image, .fit = ImageFit::Cover, .radius = size * 0.5F, .width = size, .height = size}
        );
        constexpr int kDecodeSize = 128;
        if (image->load(*ctx.renderer, ctx.avatar, {.targetSize = kDecodeSize, .mipmap = true}) != ImageLoad::Failed) {
          return node;
        }
      }
      return ui::row(
          {.align = FlexAlign::Center,
           .justify = FlexJustify::Center,
           .fill = frameColors().avatarFill,
           .radius = size * 0.5F,
           .width = size,
           .height = size},
          ui::label({
              .text = StringUtils::truncateUtf8CodePoints(ctx.userName, 1),
              .fontSize = Tokens::typeTitle2.size * ctx.scale,
              .fontWeight = FontWeight::SemiBold,
              .color = frameColors().avatarInitial,
          })
      );
    }

    std::unique_ptr<Button> makeProfileRow(
        const SettingsSidebarContext& ctx, bool selected, std::function<void()> open
    ) {
      const float scale = ctx.scale;
      const SelectionStyle style = selectionStyle();
      return ui::button({
          .contentAlign = ButtonContentAlign::Start,
          .variant = ButtonVariant::Tab,
          .customPalette = selected ? std::optional{selectedRowPalette(style.navFill, style.rowLabel)} : std::nullopt,
          .minHeight = metrics::kSidebarProfileHeight * scale,
          .paddingV = 0.0F,
          .paddingH = metrics::kSidebarProfilePaddingH * scale,
          .gap = Tokens::spaceP12 * scale,
          .radius = Style::scaledRadius(metrics::kGroupRadius, scale),
          .onClick = std::move(open),
          .configure = [&](Button& row) {
            row.addChild(avatarCircle(ctx));
            auto words = ui::column({.align = FlexAlign::Start, .flexGrow = 1.0F});
            words->addChild(
                ui::label({
                    .text = ctx.userName,
                    .fontSize = Tokens::typeTitle3.size * scale,
                    .fontWeight = FontWeight::SemiBold,
                    .color = colorSpecFromRole(ColorRole::Label1),
                    .maxLines = 1,
                    .ellipsize = TextEllipsize::End,
                })
            );
            words->addChild(
                ui::label({
                    .text = ctx.userCaption,
                    .fontSize = Style::fontSizeCaption * scale,
                    .color = colorSpecFromRole(ColorRole::Label2),
                    .maxLines = 1,
                    .ellipsize = TextEllipsize::End,
                })
            );
            row.addChild(std::move(words));
          },
      });
    }

  } // namespace

  SidebarRows sidebarRows(std::size_t names, std::size_t groups, float height) {
    const SidebarRows full{.row = metrics::kSidebarRowHeight, .gap = metrics::kSidebarGroupGap};
    const auto rows = static_cast<float>(names);
    const auto gaps = static_cast<float>(groups > 0 ? groups - 1 : 0);
    const float need = rows * full.row + gaps * full.gap;
    if (names == 0 || height >= need) {
      return full;
    }
    const float gap = std::max(full.gap * height / need, full.gap / 2.0F);
    return {.row = std::max(std::floor((height - gaps * gap) / rows), metrics::kNavRowTight), .gap = gap};
  }

  void fitSettingsSidebar(ScrollView& view, float height, float scale) {
    const auto& lists = view.content()->children();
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
    const SettingsPage* profile = nullptr;
    for (const SettingsPage* page : ctx.pages) {
      if (page->id == kSidebarProfilePage) {
        profile = page;
        continue;
      }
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
        .viewportPaddingH = metrics::kSidebarPadding * scale,
        .viewportPaddingV = 0.0F,
        .flexGrow = 1.0F,
        .configure = [](ScrollView& view) {
          view.clearFill();
          view.clearBorder();
        },
    });
    scroll->content()->setDirection(FlexDirection::Vertical);
    scroll->content()->setAlign(FlexAlign::Stretch);
    scroll->content()->addChild(std::move(list));

    const float padding = metrics::kSidebarPadding * scale;
    auto top = ui::column({.align = FlexAlign::Stretch});
    top->setPadding(0.0F, padding, metrics::kSidebarProfileGapBelow * scale, padding);
    top->addChild(ui::row({.align = FlexAlign::Stretch}, std::move(ctx.search)));
    if (profile != nullptr) {
      auto above = ui::column({.align = FlexAlign::Stretch});
      above->setPadding(metrics::kSidebarProfileGapAbove * scale, 0.0F, 0.0F, 0.0F);
      above->addChild(makeProfileRow(ctx, profile->id == ctx.selected, [open = ctx.open] {
        open(std::string(kSidebarProfilePage));
      }));
      top->addChild(std::move(above));
    }

    auto side = ui::column({.align = FlexAlign::Stretch, .width = metrics::kSidebarWidth * scale});
    side->setPadding(padding, 0.0F, padding, 0.0F);
    side->addChild(std::move(top));
    side->addChild(std::move(scroll));
    return side;
  }

} // namespace settings
