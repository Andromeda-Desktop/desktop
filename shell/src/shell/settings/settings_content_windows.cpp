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
#include "tokens/window_buttons.h"
#include "ui/builders.h"
#include "ui/controls/flex.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <functional>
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
        out += rect(at, 2.5F, picture::fill(picture::sheetColor()) + picture::paleEdge());
      }
      return out;
    }

    // The window in use has the accent on its bar.
    std::string used(float x, float y, float w) {
      return rect({x + 3.0F, y + 3.0F, w - 6.0F, 2.0F}, 1.0F, picture::fill(ColorRole::Accent));
    }

    // Three windows on the desktop in each arrangement.
    std::string arrangementBody(const std::string& mode) {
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

    // The other desktops in an overview, fainter than the one in use.
    std::string faint() { return picture::fill(picture::brightColor(), 0.4F) + picture::paleEdge(); }

    std::string desktops(std::initializer_list<Place> places) {
      std::string out;
      for (const Place& at : places) {
        out += rect(at, 1.5F, faint());
      }
      return out;
    }

    // The desktops as each overview lays them out, over the dimmed wallpaper; the one in use shows its windows.
    std::string overviewBody(const std::string& style) {
      const std::string shade = rect({0, 0, 80, 50}, 0.0F, picture::fill(rgba(0.0F, 0.0F, 0.0F, 1.0F), 0.3F));
      if (style == "spaces") {
        return shade
            + desktops({{14, 4, 11, 7}, {28, 4, 11, 7}, {42, 4, 11, 7}, {56, 4, 11, 7}})
            + sheets({{10, 17, 28, 25}, {42, 17, 28, 25}})
            + used(10, 17, 28);
      }
      if (style == "taskview") {
        return shade
            + sheets({{12, 6, 26, 20}, {42, 6, 26, 20}})
            + used(12, 6, 26)
            + desktops({{17, 35, 14, 9}, {33, 35, 14, 9}, {49, 35, 14, 9}});
      }
      if (style == "strip") {
        return shade
            + desktops({{10, -3, 60, 9}, {10, 44, 60, 9}})
            + sheets({{10, 12, 28, 26}, {42, 12, 28, 26}})
            + used(10, 12, 28);
      }
      if (style == "grid") {
        return shade
            + desktops({{4, 4, 21, 12}, {29.5F, 4, 21, 12}, {55, 4, 21, 12}, {4, 34, 21, 12}, {29.5F, 34, 21, 12},
                        {55, 34, 21, 12}, {4, 19, 14, 12}, {62, 19, 14, 12}})
            + sheets({{21, 13, 38, 24}})
            + used(21, 13, 38);
      }
      // The neighbours turn away from the desktop in the middle: their inner side is the near one.
      return shade
          + std::format(R"(<path d="M-6 14 L17 9 L17 41 L-6 36 Z" {}/>)", faint())
          + std::format(R"(<path d="M86 14 L63 9 L63 41 L86 36 Z" {}/>)", faint())
          + sheets({{20, 11, 40, 28}})
          + used(20, 11, 40);
    }

    // The corner of a window with its buttons, in the look and on the side they have (ui/controls/window_buttons.cpp).
    std::string titleBarBody(const std::string& style, bool left) {
      constexpr float kEdge = 9.0F;
      constexpr float kTop = 8.0F;
      constexpr float kBar = 15.0F;
      constexpr float kMark = 5.6F;
      const bool windows = style == "windows";
      const bool mac = style == "macos";
      const std::string paper = picture::fill(picture::sheetColor());
      const std::string strong = picture::fill(ColorRole::Label2);
      const std::string quiet = picture::fill(ColorRole::Fill3);
      const float middle = kTop + kBar * 0.5F;
      const float step = windows ? 13.0F : 10.0F;
      const float first = windows ? 6.5F : 9.0F;
      // The left of a part that stands `inwards` from the window's edge.
      const auto at = [&](float inwards, float width) {
        return (left ? kEdge + inwards : 80.0F - kEdge - inwards) - width * 0.5F;
      };
      std::string out = rect({left ? kEdge : -kEdge, kTop, 80, 35}, 4.5F, paper + picture::paleEdge());
      if (windows) {
        out += rect({at(first, step), kTop, step, kBar - 2.0F}, 3.0F, picture::fill(ColorRole::Danger));
      }
      const float y = middle - kMark * 0.5F;
      const auto light = [&](float x, std::uint32_t color) {
        return rect({x, y, kMark, kMark}, kMark * 0.5F, picture::fill(rgbaHex(color)));
      };
      const float closeAt = at(first, kMark);
      // Close is outermost. Maximize stands beside it on the right, minimize on the left and in macOS lights.
      const bool maximizeFirst = !left && !mac;
      const float maximizeAt = at(first + (maximizeFirst ? step : 2.0F * step), kMark);
      const float minimizeAt = at(first + (maximizeFirst ? 2.0F * step : step), kMark);
      if (mac) {
        out += light(closeAt, Tokens::componentWindowButtonsClose)
            + light(minimizeAt, Tokens::componentWindowButtonsMinimize)
            + light(maximizeAt, Tokens::componentWindowButtonsZoom);
      } else {
        for (const int turn : {45, -45}) {
          out += std::format(
              R"svg(<g transform="rotate({} {} {})">{}</g>)svg", turn, closeAt + kMark * 0.5F, middle,
              rect({closeAt, middle - 0.7F, kMark, 1.4F}, 0.7F, windows ? picture::fill(ColorRole::OnAccent) : strong)
          );
        }
        out += rect({maximizeAt, y, kMark, kMark}, 1.4F, strong)
            + rect({maximizeAt + 1.3F, y + 1.3F, kMark - 2.6F, kMark - 2.6F}, 0.6F, paper)
            + rect({minimizeAt, middle - 0.7F, kMark, 1.4F}, 0.7F, strong);
      }
      const float words = left ? 18.0F : 14.0F;
      return out + rect({words, 28, 44, 3.4F}, 1.7F, quiet) + rect({words, 35, 30, 3.4F}, 1.7F, quiet);
    }

    // Alt+Tab: windows in depth, or a box of small ones. The chosen one has the accent round it.
    std::string switcherBody(const std::string& style) {
      const std::string accent = picture::fill(ColorRole::Accent);
      if (style == "compact") {
        return rect({6, 15, 68, 20}, 4.0F, picture::fill(picture::glassColor()) + picture::paleEdge())
            + rect({31, 19, 18, 12}, 2.5F, accent)
            + sheets({{10, 20, 16, 10}, {32, 20, 16, 10}, {54, 20, 16, 10}});
      }
      return sheets({{3, 17, 24, 16}, {53, 17, 24, 16}, {12, 13, 28, 24}, {40, 13, 28, 24}})
          + rect({19, 8, 42, 34}, 3.5F, accent)
          + sheets({{20, 9, 40, 32}});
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

    // A card's row with its pictures under the name.
    std::unique_ptr<Flex> pictureRow(std::string title, std::unique_ptr<Flex> pictures, float scale) {
      auto row = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * scale});
      row->setPadding(Tokens::spaceP12 * scale, 0.0F);
      row->addChild(
          ui::label({
              .text = std::move(title),
              .fontSize = Style::fontSizeBody * scale,
              .fontWeight = FontWeight::Medium,
              .color = colorSpecFromRole(ColorRole::Label1),
              .maxLines = 1,
          })
      );
      row->addChild(std::move(pictures));
      return row;
    }

    constexpr std::array<std::string_view, 4> kCorners = {"top_left", "top_right", "bottom_left", "bottom_right"};

    const SettingEntry* cornerRow(const RowPieces& page, std::string_view corner) {
      return page.row("andromeda.hot_corners." + std::string(corner) + ".action");
    }

  } // namespace

  void addSettingsWindows(Flex& content, SettingsWindowsContext ctx) {
    const RowPieces page(*ctx.factory, std::move(ctx.rows));
    const float scale = page.scale();
    const Miniature mini{.renderer = ctx.renderer, .wallpaper = std::move(ctx.wallpaper)};
    // Every choice of looks on the page stands in the same four columns.
    const auto looks = [&](const SettingEntry& row, std::initializer_list<std::string_view> order,
                           std::function<std::string(const std::string& value)> body) {
      constexpr std::size_t kColumns = 4;
      const float width = std::max(
          pieces::kChoiceWidth,
          (metrics::liveContentWidth() - static_cast<float>(kColumns - 1) * Tokens::spaceP16) / kColumns
      );
      return page.pictures(
          row, order,
          [mini, body = std::move(body)](const std::string& value, float drawn) {
            return mini.draw(drawn, [body, value] { return body(value); });
          },
          {}, width, kColumns
      );
    };
    // On the page, not in a card.
    const auto addLooks = [&](std::string title, const SettingEntry& row,
                              std::initializer_list<std::string_view> order,
                              std::function<std::string(const std::string& value)> body) {
      content.addChild(pieces::heading(std::move(title), scale));
      auto group = ui::column({.align = FlexAlign::Stretch});
      page.add(*group, looks(row, order, std::move(body)), {&row});
      content.addChild(std::move(group));
    };

    const auto* mode = page.row("andromeda.layout.mode");
    if (mode == nullptr) {
      content.addChild(pieces::note(text("not-ready"), scale));
      return;
    }
    addLooks(text("stand"), *mode, {"floating", "scrolling", "dwindle", "master"}, arrangementBody);

    if (const auto* gap = page.row("andromeda.layout.gap"); gap != nullptr) {
      pieces::Amount amount = page.slider(*gap, text("gaps"), kWideGap);
      amount.low = pieces::amountWord(text("gaps-none"), scale);
      amount.high = pieces::amountWord(text("gaps-wide"), scale);
      auto room = group::card(scale);
      page.add(*room, page.sliderRow(text("gaps"), std::move(amount)), {gap});
      content.addChild(std::move(room));
    }

    const auto* overview = page.row("andromeda.overview.style");
    const auto* closes = page.row("shell.andromeda_overview_close_on_launch_enabled");
    const auto* each = page.row("andromeda.workspaces.per-workspace");
    if (overview != nullptr) {
      addLooks(text("overview-part"), *overview, {"spaces", "taskview", "strip", "deck", "grid"}, overviewBody);
    }
    auto workspaces = group::card(scale);
    page.control(*workspaces, closes, text("overview-closes"));
    if (each != nullptr) {
      page.add(
          *workspaces,
          group::link(text("each-workspace"), each->subtitle, scale, std::get<ButtonSetting>(each->control).action),
          {each}
      );
    }
    if (group::hasRows(*workspaces)) {
      group::rule(*workspaces, scale);
      content.addChild(std::move(workspaces));
    }

    const auto* shown = page.row("andromeda.appearance.title_bar.mode");
    const auto* style = page.row("andromeda.appearance.title_bar.style");
    const auto* side = page.row("andromeda.appearance.title_bar.button_position");
    if (style != nullptr) {
      const auto* sides = side != nullptr ? std::get_if<SelectSetting>(&side->control) : nullptr;
      addLooks(
          text("title-bars"), *style, {"andromeda", "macos", "windows"},
          [left = sides != nullptr && sides->selectedValue == "left"](const std::string& look) {
            return titleBarBody(look, left);
          }
      );
    }
    if (shown != nullptr || side != nullptr) {
      auto bars = group::card(scale);
      page.words(*bars, shown, text("title-bars-show"), {"auto", "on", "off"}, [](const SelectOption& option) {
        return text("title-bars-" + option.value);
      });
      page.words(*bars, side, text("buttons-side"), {"left", "right"});
      group::rule(*bars, scale);
      content.addChild(std::move(bars));
      content.addChild(pieces::note(text("title-bars-note"), scale));
    }

    const OpenPart& open = ctx.parts;
    auto parts = group::card(scale);
    const auto* snap = page.row("andromeda.input.window_snapping");
    const auto* hover = page.row("andromeda.input.snap_layouts_hover");
    const auto* groups = page.row("andromeda.input.snap_groups");
    const auto* center = page.row("andromeda.layout.scrolling.center_focused");
    const auto* follows = page.row("andromeda.input.focus.follows_mouse");
    const auto* floating = page.row("andromeda.input.focus.follows_mouse_floating");
    const auto* dim = page.row("andromeda.animation.dim_unfocused.enabled");
    const auto* dark = page.row("andromeda.animation.dim_unfocused.dim");
    page.part(
        *parts, open, "snapping-part", text("snapping-part"),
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

    const auto* look = page.row("shell.window_switcher.style");
    const auto* recent = page.row("shell.window_switcher.mru");
    const auto* workspace = page.row("shell.window_switcher.current_workspace_only");
    const auto* displays = page.row("shell.window_switcher.show_all_outputs");
    page.part(*parts, open, "switcher", text("switcher"), chosen(look), {look, recent, workspace, displays},
              [&](Flex& card) {
      if (look != nullptr) {
        page.add(
            card, pictureRow(text("switcher-look"), looks(*look, {"carousel", "compact"}, switcherBody), scale), {look}
        );
      }
      page.control(card, recent, text("switcher-recent"));
      page.control(card, workspace, text("switcher-workspace"));
      page.control(card, displays, text("switcher-displays"));
    });

    const auto used = std::ranges::count_if(kCorners, [&](std::string_view corner) {
      const auto* row = cornerRow(page, corner);
      const auto* select = row != nullptr ? std::get_if<SelectSetting>(&row->control) : nullptr;
      return select != nullptr && !select->selectedValue.empty() && select->selectedValue != "none";
    });
    page.part(
        *parts, open, "corners", text("corners"),
        used == 0 ? i18n::tr("settings.window.none")
                  : i18n::tr("settings.windows-page.corners-used", "count", std::to_string(used)),
        {cornerRow(page, kCorners[0]), cornerRow(page, kCorners[1]), cornerRow(page, kCorners[2]),
         cornerRow(page, kCorners[3])},
        [&](Flex& card) {
          // Two by two, each corner's choice where the corner is.
          auto screen = pieces::pairs(scale);
          for (const std::string_view corner : kCorners) {
            const auto* row = cornerRow(page, corner);
            if (row == nullptr) {
              continue;
            }
            auto cell = ui::column({.align = FlexAlign::Start, .gap = Tokens::spaceP8 * scale});
            cell->setPadding(Tokens::spaceP8 * scale, 0.0F);
            cell->addChild(
                ui::label({
                    .text = cornerName(corner),
                    .fontSize = Style::fontSizeBody * scale,
                    .color = colorSpecFromRole(ColorRole::Label2),
                    .maxLines = 1,
                })
            );
            cell->addChild(page.factory().makeEntryControl(*row));
            page.add(*screen, std::move(cell), {row});
          }
          card.addChild(std::move(screen));
          card.addChild(pieces::note(text("corners-note"), scale));
        }
    );
    if (group::hasRows(*parts)) {
      group::rule(*parts, scale);
      content.addChild(std::move(parts));
    }
  }

} // namespace settings
