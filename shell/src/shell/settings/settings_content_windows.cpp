#include "shell/settings/settings_content_windows.h"

#include "i18n/i18n.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_group.h"
#include "shell/settings/settings_pages.h"
#include "shell/settings/settings_picture.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_registry.h"
#include "shell/settings/settings_row_pieces.h"
#include "shell/settings/settings_selection_style.h"
#include "ui/builders.h"
#include "ui/controls/flex.h"
#include "ui/style.h"

#include <algorithm>
#include <array>
#include <initializer_list>
#include <memory>
#include <utility>
#include <variant>
#include <vector>

namespace settings {

  namespace {

    using picture::Place;
    using picture::rect;

    std::string text(std::string_view key) { return i18n::tr("settings.windows-page." + std::string(key)); }

    // Gaps above this are rare; the slider still shows and keeps one.
    constexpr double kWideGap = 48.0;

    std::string sheets(std::initializer_list<Place> places) {
      std::string out;
      for (const Place& at : places) {
        out += rect(at, 2.5F, picture::fill(picture::sheetColor()));
      }
      return out;
    }

    // Three windows on the desktop in each arrangement; the one in use has the accent on its bar.
    std::string arrangementBody(const std::string& mode) {
      const auto used = [](float x, float y, float w) {
        return rect({x + 3.0F, y + 3.0F, w - 6.0F, 2.0F}, 1.0F, picture::fill(ColorRole::Accent));
      };
      if (mode == "floating") {
        return sheets({{10, 8, 34, 22}})
            + rect({29.2F, 17.2F, 41.6F, 27.6F}, 3.0F, picture::fill(ColorRole::Fill3))
            + sheets({{30, 18, 40, 26}})
            + used(30, 18, 40);
      }
      if (mode == "scrolling") {
        return sheets({{-14, 7, 24, 36}, {13, 7, 26, 36}, {42, 7, 26, 36}, {71, 7, 24, 36}}) + used(13, 7, 26);
      }
      if (mode == "dwindle") {
        return sheets({{5, 7, 34, 36}, {42, 7, 33, 16.5F}, {42, 26.5F, 15, 16.5F}, {60, 26.5F, 15, 16.5F}})
            + used(5, 7, 34);
      }
      return sheets({{5, 7, 43, 36}, {51, 7, 24, 10}, {51, 20, 24, 10}, {51, 33, 24, 10}}) + used(5, 7, 43);
    }

    std::string cornerName(std::string_view corner) {
      std::string key(corner);
      std::ranges::replace(key, '_', '-');
      return text(key);
    }

    // The words of the option a select row stands on.
    std::string chosen(const SettingEntry* row) {
      const auto* select = row != nullptr ? std::get_if<SelectSetting>(&row->control) : nullptr;
      if (select == nullptr) {
        return {};
      }
      const auto it = std::ranges::find(select->options, select->selectedValue, &SelectOption::value);
      return it != select->options.end() ? it->label : std::string{};
    }

    constexpr std::array<std::string_view, 4> kCorners = {"top_left", "top_right", "bottom_left", "bottom_right"};

    const SettingEntry* cornerRow(const RowPieces& page, std::string_view corner) {
      return page.row("andromeda.hot_corners." + std::string(corner) + ".action");
    }

    // A row that opens its part under it. The part opens by itself for a search result inside it.
    void addPart(
        Flex& card, const SettingsWindowsContext& ctx, float scale, std::string_view key, std::string value,
        std::initializer_list<const SettingEntry*> rows, const std::function<void(Flex&)>& fill
    ) {
      if (std::ranges::all_of(rows, [](const SettingEntry* row) { return row == nullptr; })) {
        return;
      }
      const bool sought = !ctx.highlight.empty() && std::ranges::any_of(rows, [&](const SettingEntry* row) {
        return row != nullptr && settingEntryKey(*row) == ctx.highlight;
      });
      if (sought) {
        *ctx.open = std::string(key);
      }
      card.addChild(group::link(
          text(key), std::move(value), scale,
          [open = ctx.open, part = std::string(key), rebuild = ctx.rebuild] {
            *open = *open == part ? std::string{} : part;
            rebuild();
          }
      ));
      if (*ctx.open == key) {
        fill(card);
      }
    }

  } // namespace

  void addSettingsWindows(Flex& content, SettingsWindowsContext ctx) {
    const RowPieces page(*ctx.factory, std::move(ctx.rows));
    const float scale = page.scale();
    const Miniature mini{.renderer = ctx.renderer, .wallpaper = std::move(ctx.wallpaper)};

    const auto* mode = page.row("andromeda.layout.mode");
    if (mode == nullptr) {
      content.addChild(pieces::note(text("not-ready"), scale));
      return;
    }
    content.addChild(pieces::heading(text("stand"), scale));
    auto looks = ui::column({.align = FlexAlign::Stretch});
    const float width =
        std::max(pieces::kChoiceWidth, (metrics::liveContentWidth() - 3.0F * Tokens::spaceP16) / 4.0F);
    page.add(
        *looks,
        page.pictures(
            *mode, {"floating", "scrolling", "dwindle", "master"},
            [mini](const std::string& value, float drawn) {
              return mini.draw(drawn, [value] { return arrangementBody(value); });
            },
            {}, width
        ),
        {mode}
    );
    content.addChild(std::move(looks));

    if (const auto* gap = page.row("andromeda.layout.gap"); gap != nullptr) {
      pieces::Amount amount = page.slider(*gap, text("gaps"), kWideGap);
      amount.low = pieces::amountWord(text("gaps-none"), scale);
      amount.high = pieces::amountWord(text("gaps-wide"), scale);
      auto room = group::card(scale);
      page.add(*room, page.sliderRow(text("gaps"), std::move(amount)), {gap});
      content.addChild(std::move(room));
    }

    const auto* shown = page.row("andromeda.appearance.title_bar.mode");
    const auto* style = page.row("andromeda.appearance.title_bar.style");
    const auto* side = page.row("andromeda.appearance.title_bar.button_position");
    if (shown != nullptr || style != nullptr || side != nullptr) {
      Flex& bars = group::add(content, text("title-bars"), scale);
      page.words(bars, shown, text("title-bars-show"), {"auto", "on", "off"}, [](const SelectOption& option) {
        return text("title-bars-" + option.value);
      });
      page.control(bars, style, text("buttons-look"));
      page.words(bars, side, text("buttons-side"), {"left", "right"});
      group::rule(bars, scale);
      content.addChild(pieces::note(text("title-bars-note"), scale));
    }

    auto parts = group::card(scale);
    const auto* snap = page.row("andromeda.input.window_snapping");
    const auto* hover = page.row("andromeda.input.snap_layouts_hover");
    const auto* groups = page.row("andromeda.input.snap_groups");
    const auto* center = page.row("andromeda.layout.scrolling.center_focused");
    const auto* follows = page.row("andromeda.input.focus.follows_mouse");
    const auto* floating = page.row("andromeda.input.focus.follows_mouse_floating");
    const auto* dim = page.row("andromeda.animation.dim_unfocused.enabled");
    const auto* dark = page.row("andromeda.animation.dim_unfocused.dim");
    addPart(
        *parts, ctx, scale, "snapping-part",
        snap != nullptr ? text(std::get<ToggleSetting>(snap->control).checked ? "snaps" : "snaps-off") : std::string{},
        {snap, hover, groups, center, follows, floating, dim, dark},
        [&](Flex& card) {
          page.control(card, snap, text("snapping"));
          page.control(card, hover, text("snap-layouts"));
          page.control(card, groups, text("snap-groups"));
          page.control(card, center, text("center"));
          page.control(card, follows, text("focus-follows"));
          page.control(card, floating, text("focus-floating"));
          page.control(card, dim, text("dim"));
          if (dark != nullptr) {
            pieces::Amount amount = page.slider(*dark, text("dim-amount"));
            amount.low = pieces::amountWord(text("dim-low"), scale);
            amount.high = pieces::amountWord(text("dim-high"), scale);
            page.add(card, page.sliderRow(text("dim-amount"), std::move(amount)), {dark});
          }
        }
    );

    const auto* overview = page.row("andromeda.overview.style");
    const auto* closes = page.row("shell.andromeda_overview_close_on_launch_enabled");
    const auto* each = page.row("andromeda.workspaces.per-workspace");
    addPart(*parts, ctx, scale, "overview-part", chosen(overview), {overview, closes, each}, [&](Flex& card) {
      page.words(card, overview, text("overview"), {"spaces", "taskview", "strip", "deck"});
      page.control(card, closes, text("overview-closes"));
      if (each != nullptr) {
        page.add(
            card,
            group::link(
                text("each-workspace"), each->subtitle, scale, std::get<ButtonSetting>(each->control).action
            ),
            {each}
        );
      }
    });

    const auto* look = page.row("shell.window_switcher.style");
    const auto* recent = page.row("shell.window_switcher.mru");
    const auto* workspace = page.row("shell.window_switcher.current_workspace_only");
    const auto* displays = page.row("shell.window_switcher.show_all_outputs");
    addPart(*parts, ctx, scale, "switcher", chosen(look), {look, recent, workspace, displays}, [&](Flex& card) {
      page.control(card, look, text("switcher-look"));
      page.control(card, recent, text("switcher-recent"));
      page.control(card, workspace, text("switcher-workspace"));
      page.control(card, displays, text("switcher-displays"));
    });

    const auto used = std::ranges::count_if(kCorners, [&](std::string_view corner) {
      const auto* row = cornerRow(page, corner);
      const auto* select = row != nullptr ? std::get_if<SelectSetting>(&row->control) : nullptr;
      return select != nullptr && !select->selectedValue.empty() && select->selectedValue != "none";
    });
    addPart(
        *parts, ctx, scale, "corners", i18n::tr("settings.windows-page.corners-used", "count", std::to_string(used)),
        {cornerRow(page, kCorners[0]), cornerRow(page, kCorners[1]), cornerRow(page, kCorners[2]),
         cornerRow(page, kCorners[3])},
        [&](Flex& card) {
          for (const std::string_view corner : kCorners) {
            page.control(card, cornerRow(page, corner), cornerName(corner));
          }
          card.addChild(pieces::note(text("corners-note"), scale));
        }
    );
    if (!parts->children().empty()) {
      group::rule(*parts, scale);
      content.addChild(std::move(parts));
    }
  }

} // namespace settings
