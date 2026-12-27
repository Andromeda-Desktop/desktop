#include "shell/settings/settings_content_desktop_layout.h"

#include "i18n/i18n.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_group.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_pages.h"
#include "shell/settings/settings_picture.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_row_pieces.h"
#include "shell/settings/settings_selection_style.h"
#include "ui/builders.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <utility>
#include <variant>

namespace settings {
  namespace {

    constexpr float kIconSizeSliderWidth = 240.0F;
    // The most room between windows the slider offers, as the Windows page does.
    constexpr double kWideGap = 48.0;

    std::string label(std::string_view key) { return i18n::tr(std::string(key)); }

    std::unique_ptr<Node> layoutPicture(
        const Miniature& mini, const std::string& preset, const DesktopMix& mix, float width
    ) {
      return mini.draw(width, [preset, mix] {
        using picture::Place;
        using picture::rect;
        const std::string glass = picture::fill(picture::brightColor()) + picture::paleEdge();
        const std::string paper = picture::fill(picture::sheetColor()) + picture::paleEdge();
        const auto islands = [&](float y) {
          return rect({4, y, 16, 4}, 2.0F, glass)
              + rect({30, y, 20, 4}, 2.0F, glass)
              + rect({60, y, 16, 4}, 2.0F, glass);
        };
        if (preset == "andromeda") {
          return islands(4) + rect({20, 12, 40, 24}, 3.0F, paper) + rect({25, 40, 30, 6}, 3.0F, glass);
        }
        if (preset == "macos") {
          return rect({0, 0, 80, 4}, 0.0F, glass)
              + rect({20, 10, 40, 25}, 3.0F, paper)
              + rect({16, 39, 48, 7}, 3.0F, glass);
        }
        if (preset == "windows") {
          return rect({16, 8, 48, 29}, 3.0F, paper) + rect({0, 43, 80, 7}, 0.0F, glass);
        }
        if (preset == "tiling") {
          return rect({4, 4, 16, 4}, 2.0F, glass)
              + rect({60, 4, 16, 4}, 2.0F, glass)
              + rect({4, 12, 35, 34}, 2.0F, paper)
              + rect({41, 12, 35, 16}, 2.0F, paper)
              + rect({41, 30, 35, 16}, 2.0F, paper);
        }
        std::string out = rect({20, 11, 40, 24}, 3.0F, paper);
        if (mix.bar && mix.islands) {
          out += islands(mix.bottom ? 42.0F : 4.0F);
        } else if (mix.bar) {
          out += rect(mix.bottom ? Place{0, 43, 80, 7} : Place{0, 0, 80, 4}, 0.0F, glass);
        }
        if (mix.dock) {
          out += rect({25, mix.bar && mix.bottom ? 33.0F : 40.0F, 30, 6}, 3.0F, glass);
        }
        return out;
      });
    }

    // A select row as a row of its choices side by side.
    void choiceRow(Flex& card, const RowPieces& page, const SettingEntry* row, std::string name) {
      if (row == nullptr) {
        return;
      }
      SelectSetting choices = std::get<SelectSetting>(row->control);
      choices.segmented = true;
      page.add(
          card, group::row(std::move(name), page.factory().makeSelect(choices, row->path), page.scale()), {row}
      );
    }

    void controlRow(Flex& card, const RowPieces& page, const SettingEntry* row, std::string name) {
      if (row != nullptr) {
        page.add(card, group::row(std::move(name), page.factory().makeEntryControl(*row), page.scale()), {row});
      }
    }

    void sliderRow(
        Flex& card, const RowPieces& page, const SettingEntry* row, std::string name, double most = 0.0
    ) {
      if (row == nullptr) {
        return;
      }
      const float scale = page.scale();
      auto slider = ui::row({.align = FlexAlign::Center, .width = kIconSizeSliderWidth * scale});
      auto amount = pieces::amount(page.slider(*row, name, most), scale);
      amount->setFlexGrow(1.0F);
      slider->addChild(std::move(amount));
      page.add(card, group::row(std::move(name), std::move(slider), scale), {row});
    }

    // One group, its rarer settings behind "More" on its own page.
    template <typename Fill>
    void addPart(
        Flex& content, const SettingsDesktopLayoutContext& ctx, std::string_view page, float scale, Fill fill
    ) {
      const std::string name = i18n::tr(settingsPageLabelKey(*settingsPageFromId(page)));
      auto more = group::more(
          label("settings.window.more"), name, scale,
          [open = ctx.open, page = std::string(page)] { open(page, {}); }
      );
      Flex& card = group::add(content, name, scale, std::move(more));
      // The card's own background is its only child while no row stands in it.
      const std::size_t empty = card.children().size();
      fill(card);
      if (card.children().size() == empty) {
        card.setVisible(false);
        card.setParticipatesInLayout(false);
        return;
      }
      group::rule(card, scale);
    }

  } // namespace

  void addSettingsDesktopLayout(Flex& content, const SettingsDesktopLayoutContext& ctx) {
    const RowPieces page(*ctx.factory, ctx.rows);
    const float scale = page.scale();
    const Miniature mini{.renderer = ctx.renderer, .wallpaper = ctx.wallpaper};
    auto stack = ui::column({.align = FlexAlign::Stretch, .gap = metrics::kPageGroupGap * scale});

    if (const auto* row = page.row("shell.desktop_layout"); row != nullptr) {
      const float width =
          std::max(pieces::kChoiceWidth, (metrics::liveContentWidth() - 3.0F * Tokens::spaceP16) / 4.0F);
      auto looks = ui::column({.align = FlexAlign::Stretch});
      page.add(
          *looks,
          page.pictures(
              *row, {"andromeda", "macos", "windows", "tiling"},
              [mini, mix = ctx.mix](const std::string& value, float drawn) {
                return layoutPicture(mini, value, mix, drawn);
              },
              {}, width
          ),
          {row}
      );
      stack->addChild(std::move(looks));
    }

    const auto open = [&ctx](std::string target, const SettingEntry* row) {
      return [open = ctx.open, target = std::move(target),
              key = row != nullptr ? settingEntryKey(*row) : std::string{}] { open(target, key); };
    };

    addPart(*stack, ctx, "bar", scale, [&](Flex& card) {
      choiceRow(card, page, page.row("bar.position"), label("settings.bar-page.place"));
      choiceRow(card, page, page.row("bar.hide"), label("settings.bar-page.hide"));
      if (const auto* lanes = page.row("bar.start"); lanes != nullptr) {
        page.add(
            card,
            group::link(
                label("settings.desktop-layout.shows"),
                i18n::trp("settings.desktop-layout.items", static_cast<std::int64_t>(ctx.barItems)), scale,
                open("bar", lanes)
            )
        );
      }
    });

    addPart(*stack, ctx, "desktop-dock", scale, [&](Flex& card) {
      choiceRow(card, page, page.row("dock.position"), label("settings.dock-page.place"));
      choiceRow(card, page, page.row("dock.hide"), label("settings.dock-page.hide"));
      sliderRow(
          card, page, page.row({"theme-overrides.dock.icon", "dock.icon_size"}), label("settings.dock-page.size")
      );
      if (const auto* running = page.row("dock.show_running"); running != nullptr) {
        page.add(
            card,
            group::link(
                label("settings.desktop-layout.shows"),
                i18n::trp("settings.desktop-layout.apps", static_cast<std::int64_t>(ctx.dockApps)), scale,
                open("desktop-dock", running)
            )
        );
      }
    });

    addPart(*stack, ctx, "windows", scale, [&](Flex& card) {
      choiceRow(card, page, page.row("andromeda.layout.mode"), label("settings.windows-page.arrangement"));
      sliderRow(card, page, page.row("andromeda.layout.gap"), label("settings.windows-page.gaps"), kWideGap);
      if (const auto* each = page.row("andromeda.workspaces.per-workspace"); each != nullptr) {
        page.add(
            card,
            group::link(
                label("settings.windows-page.each-workspace"), each->subtitle, scale,
                std::get<ButtonSetting>(each->control).action
            ),
            {each}
        );
      }
      if (const auto* focus = page.row("andromeda.input.focus.follows_mouse"); focus != nullptr) {
        controlRow(card, page, focus, label("settings.windows-page.focus-follows"));
      }
    });

    content.addChild(std::move(stack));
  }

} // namespace settings
