#include "shell/settings/settings_content_windows.h"

#include "i18n/i18n.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_picture.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_registry.h"
#include "shell/settings/settings_row_pieces.h"
#include "ui/builders.h"
#include "ui/controls/flex.h"
#include "ui/style.h"

#include <algorithm>
#include <format>
#include <initializer_list>
#include <memory>
#include <utility>

namespace settings {

  namespace {

    using picture::Place;
    using picture::rect;

    std::string text(std::string_view key) { return i18n::tr("settings.windows-page." + std::string(key)); }

    // Gaps above this are rare; the slider still shows and keeps one.
    constexpr double kWideGap = 48.0;

    std::string paper() { return picture::fill(picture::sheetColor()); }
    std::string glass() { return picture::fill(picture::brightColor()); }

    std::string sheets(std::initializer_list<Place> places) {
      std::string out;
      for (const Place& at : places) {
        out += rect(at, 2.5F, paper());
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

    std::string overviewBody(const std::string& style) {
      const std::string shade = rect({0, 0, 80, 50}, 0.0F, picture::fill(Color{0.0F, 0.0F, 0.0F, 1.0F}, 0.3F));
      if (style == "spaces") {
        return shade
            + rect({14, 4, 11, 7}, 1.5F, glass())
            + rect({28, 4, 11, 7}, 1.5F, glass())
            + rect({42, 4, 11, 7}, 1.5F, glass())
            + rect({56, 4, 11, 7}, 1.5F, glass())
            + sheets({{17, 17, 46, 27}});
      }
      if (style == "taskview") {
        return shade
            + sheets({{12, 7, 26, 18}, {42, 7, 26, 18}})
            + rect({10, 33, 13, 9}, 1.5F, glass())
            + rect({26, 33, 13, 9}, 1.5F, glass())
            + rect({42, 33, 13, 9}, 1.5F, glass());
      }
      if (style == "strip") {
        return shade
            + rect({8, 2, 64, 6}, 2.0F, glass())
            + sheets({{10, 13, 28, 24}, {42, 13, 28, 24}})
            + rect({8, 42, 64, 6}, 2.0F, glass());
      }
      return shade
          + rect({-6, 13, 20, 24}, 2.0F, glass())
          + rect({66, 13, 20, 24}, 2.0F, glass())
          + sheets({{20, 8, 40, 34}});
    }

    // The corner of a window with its buttons, in the look and on the side they have.
    std::string titleBarBody(const std::string& style, bool left) {
      constexpr float kEdge = 9.0F;
      constexpr float kTop = 12.0F;
      constexpr float kBar = 15.0F;
      constexpr float kMark = 5.6F;
      const std::string strong = picture::fill(ColorRole::Label2);
      const std::string quiet = picture::fill(ColorRole::Fill3);
      const float middle = kTop + kBar * 0.5F;
      // Closes, then the two others, from the edge inwards.
      const auto at = [&](float inwards, float width) {
        return left ? kEdge + inwards - width * 0.5F : 80.0F - kEdge - inwards - width * 0.5F;
      };
      std::string out = rect({left ? kEdge : -kEdge, kTop, 80, 60}, 4.5F, paper());
      const float step = style == "windows" ? 13.0F : 10.0F;
      const float first = style == "windows" ? 6.5F : 9.0F;
      if (style == "windows") {
        out += rect({at(first, step), kTop, step, kBar - 2.0F}, 3.0F, picture::fill(ColorRole::Danger));
      }
      for (int i = 0; i < 3; ++i) {
        const float x = at(first + static_cast<float>(i) * step, kMark);
        const float y = middle - kMark * 0.5F;
        if (style == "macos") {
          const ColorRole role = i == 0 ? ColorRole::Danger : i == 1 ? ColorRole::Warning : ColorRole::Success;
          out += rect({x, y, kMark, kMark}, kMark * 0.5F, picture::fill(role));
        } else if (i == 0) {
          const std::string ink = style == "windows" ? picture::fill(ColorRole::OnAccent) : strong;
          for (const int turn : {45, -45}) {
            out += std::format(
                R"svg(<g transform="rotate({} {} {})">{}</g>)svg", turn, x + kMark * 0.5F, middle,
                rect({x, middle - 0.7F, kMark, 1.4F}, 0.7F, ink)
            );
          }
        } else if (i == 1) {
          out += rect({x, y, kMark, kMark}, 1.4F, strong)
              + rect({x + 1.3F, y + 1.3F, kMark - 2.6F, kMark - 2.6F}, 0.6F, paper());
        } else {
          out += rect({x, middle - 0.7F, kMark, 1.4F}, 0.7F, strong);
        }
      }
      const float text = left ? 18.0F : 14.0F;
      return out + rect({text, 33, 44, 3.4F}, 1.7F, quiet) + rect({text, 41, 30, 3.4F}, 1.7F, quiet);
    }

    std::string cornerName(std::string_view corner) {
      std::string key(corner);
      std::ranges::replace(key, '_', '-');
      return text(key);
    }

    std::string selected(const SettingEntry* row, std::string fallback) {
      const auto* select = row != nullptr ? std::get_if<SelectSetting>(&row->control) : nullptr;
      return select != nullptr && !select->selectedValue.empty() ? select->selectedValue : std::move(fallback);
    }

    // Nothing for a group whose rows this desktop has not.
    void addGroup(Flex& content, std::string title, std::unique_ptr<Flex> group, float scale) {
      if (group->children().empty()) {
        return;
      }
      if (!title.empty()) {
        content.addChild(pieces::heading(std::move(title), scale));
      }
      content.addChild(std::move(group));
    }

  } // namespace

  void addSettingsWindows(Flex& content, SettingsWindowsContext ctx) {
    const RowPieces page(*ctx.factory, std::move(ctx.rows));
    const float scale = page.scale();
    const Miniature mini{.renderer = ctx.renderer, .wallpaper = std::move(ctx.wallpaper)};

    auto looks = pieces::pairs(scale);
    if (const auto* row = page.row("andromeda.layout.mode"); row != nullptr) {
      page.add(
          *looks,
          pieces::titled(
              text("arrangement"),
              page.pictures(
                  *row, {"floating", "scrolling", "dwindle", "master"},
                  [mini](const std::string& mode, float width) {
                    return mini.draw(width, [mode] { return arrangementBody(mode); });
                  }
              ),
              scale
          ),
          {row}
      );
    }
    if (const auto* row = page.row("andromeda.overview.style"); row != nullptr) {
      page.add(
          *looks,
          pieces::titled(
              text("overview"),
              page.pictures(
                  *row, {"spaces", "taskview", "strip", "deck"},
                  [mini](const std::string& style, float width) {
                    return mini.draw(width, [style] { return overviewBody(style); });
                  }
              ),
              scale
          ),
          {row}
      );
    }
    page.amount(
        *looks, page.row("andromeda.layout.gap"), text("gaps"), pieces::amountWord(text("gaps-none"), scale),
        pieces::amountWord(text("gaps-wide"), scale), pieces::Room::Tight, kWideGap
    );
    page.line(*looks, page.row("shell.andromeda_overview_close_on_launch_enabled"), text("overview-closes"));
    if (const auto* each = page.row("andromeda.workspaces.per-workspace"); each != nullptr) {
      auto now = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale});
      now->addChild(page_rows::valueText(each->subtitle, scale));
      now->addChild(page_rows::chevronButton(each->title, scale, std::get<ButtonSetting>(each->control).action));
      page.add(*looks, pieces::line({}, text("each-workspace"), std::move(now), scale), {each});
    }
    page.line(*looks, page.row("andromeda.layout.scrolling.center_focused"), text("center"));
    page.line(*looks, page.row("andromeda.input.window_snapping"), text("snapping"));
    page.line(*looks, page.row("andromeda.input.snap_layouts_hover"), text("snap-layouts"));
    page.line(*looks, page.row("andromeda.input.snap_groups"), text("snap-groups"));
    addGroup(content, {}, std::move(looks), scale);

    auto bars = pieces::pairs(scale);
    const auto* style = page.row("andromeda.appearance.title_bar.style");
    const auto* side = page.row("andromeda.appearance.title_bar.button_position");
    const auto* shown = page.row("andromeda.appearance.title_bar.mode");
    if (style != nullptr) {
      const bool left = selected(side, "right") == "left";
      page.add(
          *bars,
          pieces::titled(
              text("buttons-look"),
              page.pictures(
                  *style, {"andromeda", "macos", "windows"},
                  [mini, left](const std::string& look, float width) {
                    return mini.draw(width, [look, left] { return titleBarBody(look, left); });
                  }
              ),
              scale
          ),
          {style}
      );
    }
    if (side != nullptr) {
      page.add(
          *bars,
          pieces::titled(
              text("buttons-side"),
              page.pictures(
                  *side, {"left", "right"},
                  [mini, look = selected(style, "andromeda")](const std::string& where, float width) {
                    return mini.draw(width, [look, where] { return titleBarBody(look, where == "left"); });
                  }
              ),
              scale
          ),
          {side}
      );
    }
    addGroup(content, text("title-bars"), std::move(bars), scale);
    if (shown != nullptr) {
      page.line(content, shown, text("title-bars-show"));
      content.addChild(pieces::note(text("title-bars-note"), scale));
    }

    auto focus = pieces::pairs(scale);
    page.line(*focus, page.row("andromeda.input.focus.follows_mouse"), text("focus-follows"));
    page.line(*focus, page.row("andromeda.input.focus.follows_mouse_floating"), text("focus-floating"));
    page.line(*focus, page.row("andromeda.animation.dim_unfocused.enabled"), text("dim"));
    page.amount(
        *focus, page.row("andromeda.animation.dim_unfocused.dim"), text("dim-amount"),
        pieces::amountWord(text("dim-low"), scale), pieces::amountWord(text("dim-high"), scale)
    );
    addGroup(content, text("focus"), std::move(focus), scale);

    auto switcher = pieces::pairs(scale);
    page.line(*switcher, page.row("shell.window_switcher.style"), text("switcher-look"));
    page.line(*switcher, page.row("shell.window_switcher.mru"), text("switcher-recent"));
    page.line(*switcher, page.row("shell.window_switcher.current_workspace_only"), text("switcher-workspace"));
    page.line(*switcher, page.row("shell.window_switcher.show_all_outputs"), text("switcher-displays"));
    addGroup(content, text("switcher"), std::move(switcher), scale);

    // Two by two, each where it is on the screen.
    auto corners = pieces::pairs(scale);
    for (const std::string_view corner : {"top_left", "top_right", "bottom_left", "bottom_right"}) {
      if (const auto* row = page.row("andromeda.hot_corners." + std::string(corner) + ".action"); row != nullptr) {
        page.line(*corners, row, cornerName(corner));
      }
    }
    if (!corners->children().empty()) {
      addGroup(content, text("corners"), std::move(corners), scale);
      content.addChild(pieces::note(text("corners-note"), scale));
    }
  }

} // namespace settings
