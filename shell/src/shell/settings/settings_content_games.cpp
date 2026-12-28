#include "shell/settings/settings_content_games.h"

#include "i18n/i18n.h"
#include "render/core/color.h"
#include "render/scene/accessible.h"
#include "shell/settings/settings_content_common.h"
#include "shell/settings/settings_group.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_picture.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_selection_style.h"
#include "shell/live_activity/stats_pick.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <array>
#include <format>
#include <string_view>
#include <utility>

namespace settings {
  namespace {

    // A game's picture in units of 80 by 30.
    constexpr float kSceneUnits = 80.0F;
    constexpr float kSceneHeight = 30.0F;

    std::string text(std::string_view key) { return i18n::tr("settings.games-page." + std::string(key)); }

    std::string_view keyOf(GameFeel feel) {
      switch (feel) {
      case GameFeel::Fast: return "fast";
      case GameFeel::Cool: return "cool";
      case GameFeel::Smooth: break;
      }
      return "smooth";
    }

    std::string shape(std::string_view points, const std::string& paint) {
      return std::format("<polygon points=\"{}\" {}/>", points, paint);
    }

    // A game: a sky with its sun, two hills and a boat on the water. The same picture in the light and in the dark.
    std::string scene() {
      return picture::rect({-6, 0, 98, 30}, 0, picture::fill(rgba(0.38F, 0.62F, 0.66F, 1.0F)))
          + picture::rect({60, 4, 6, 6}, 3.0F, picture::fill(rgba(0.97F, 0.87F, 0.62F, 1.0F)))
          + shape("-8,21 14,8 36,21", picture::fill(rgba(0.20F, 0.42F, 0.46F, 1.0F)))
          + shape("24,21 48,12 76,21", picture::fill(rgba(0.15F, 0.33F, 0.38F, 1.0F)))
          + shape("60,21 80,14 94,21", picture::fill(rgba(0.20F, 0.42F, 0.46F, 1.0F)))
          + picture::rect({-6, 21, 98, 9}, 0, picture::fill(rgba(0.08F, 0.22F, 0.28F, 1.0F)))
          + shape("40,23 50,23 48,26 42,26", picture::fill(rgba(0.85F, 0.36F, 0.26F, 1.0F)))
          + shape("45,12 45,22 51.5,22", picture::fill(rgba(0.96F, 0.94F, 0.88F, 1.0F)));
    }

    // With the line of its frame times in the corner: even, quick with a tear across the picture, or flat and slow.
    std::string sceneBody(GameFeel feel) {
      std::string out = "<defs><clipPath id=\"all\"><rect width=\"80\" height=\"30\" rx=\"2.6\"/></clipPath>"
                        "<clipPath id=\"down\"><rect y=\"17\" width=\"80\" height=\"13\"/></clipPath></defs>"
                        "<g clip-path=\"url(#all)\">";
      out += scene();
      if (feel == GameFeel::Fast) {
        out += "<g clip-path=\"url(#down)\"><g transform=\"translate(-2.5 0)\">" + scene() + "</g></g>";
      }
      constexpr std::string_view kEven = "5,5.6 7,5.2 9,5.8 11,5.3 13,5.7 15,5.3 17,5.6";
      constexpr std::string_view kQuick = "5,6.4 6.5,5 8,6.6 10,5.6 11.5,6.8 13.5,5.2 15,6.4 17,5.8";
      constexpr std::string_view kFlat = "5,5.5 17,5.5";
      out += picture::rect({2.5F, 2.5F, 17, 6}, 3.0F, picture::fill(rgba(0.05F, 0.10F, 0.13F, 1.0F), 0.72F));
      out += std::format(
          "<polyline points=\"{}\" fill=\"none\" stroke=\"#ffffff\" stroke-width=\"0.6\" stroke-linecap=\"round\" "
          "stroke-linejoin=\"round\"/>",
          feel == GameFeel::Fast ? kQuick : feel == GameFeel::Cool ? kFlat : kEven
      );
      return out + "</g>";
    }

    // Three cards: the picture, the name and what it does, before it is pressed.
    void addFeel(Flex& content, const SettingsGamesContext& ctx) {
      constexpr std::array kFeels{GameFeel::Smooth, GameFeel::Fast, GameFeel::Cool};
      const float scale = ctx.scale;
      const float wide = (metrics::liveContentWidth() - 2.0F * Tokens::spaceP16) / 3.0F;
      const float inner = wide - 2.0F * Tokens::spaceP12;
      auto cards = ui::row({.align = FlexAlign::Stretch, .gap = Tokens::spaceP16 * scale, .fillWidth = true});
      for (const GameFeel feel : kFeels) {
        const bool chosen = ctx.feel == feel;
        const std::string name = text(keyOf(feel));
        const float radius = Style::scaledRadius(Tokens::radiusR12, scale);
        cards->addChild(
            ui::button({
                .variant = ButtonVariant::Ghost,
                .padding = Tokens::spaceP12 * scale,
                .radius = radius,
                .onClick = [set = ctx.setFeel, feel] { set(feel); },
                .configure =
                    [&](Button& card) {
                      card.setDirection(FlexDirection::Vertical);
                      card.setAlign(FlexAlign::Start);
                      card.setJustify(FlexJustify::Start);
                      // From the top, so the pictures and names line up whatever a card's words take.
                      card.setContentAlign(ButtonContentAlign::Start);
                      card.setGap(Tokens::spaceP8 * scale);
                      card.setMinWidth(wide * scale);
                      Picture drawing(
                          inner * scale, kSceneUnits, kSceneHeight,
                          Style::scaledRadius(Tokens::radiusR8, kSceneUnits / inner)
                      );
                      drawing.art([feel] { return sceneBody(feel); });
                      drawing.root().setHitTestVisible(false);
                      card.addChild(drawing.take());
                      card.addChild(page_rows::title(name, scale));
                      card.addChild(ui::label({
                          .text = text(std::string(keyOf(feel)) + "-why"),
                          .fontSize = Style::fontSizeCaption * scale,
                          .color = colorSpecFromRole(ColorRole::Label2),
                          .maxWidth = inner * scale,
                          .maxLines = 4,
                      }));
                      card.setAccessible(
                          {.role = AccessibleRole::RadioButton, .name = name, .checked = chosen, .actionName = "press"}
                      );
                      card.setCheckBadge(
                          chosen, scale, radius, /*badge=*/false, colorSpecFromRole(ColorRole::Accent)
                      );
                    },
            })
        );
      }
      content.addChild(pieces::heading(text("feel"), scale));
      content.addChild(std::move(cards));
      const auto say = [&](const char* glyph, std::string words, ColorRole role) {
        if (words.empty()) {
          return;
        }
        auto line = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale, .fillWidth = true});
        line->addChild(page_rows::symbol(glyph, Tokens::sizeSymbolInline * scale, role));
        line->addChild(
            ui::label({
                .text = std::move(words),
                .fontSize = Style::fontSizeCaption * scale,
                .color = colorSpecFromRole(ColorRole::Label2),
                .maxLines = 2,
                .flexGrow = 1.0F,
            })
        );
        content.addChild(std::move(line));
      };
      say("alert-triangle", ctx.refused, ColorRole::Danger);
      say("check", ctx.onNow, ColorRole::Success);
    }

    std::unique_ptr<Node> gameSelect(
        std::vector<std::string> options, std::size_t selected, float scale, std::function<void(std::size_t)> pick
    ) {
      return ui::select({
          .options = std::move(options),
          .selectedIndex = selected,
          .fontSize = Style::fontSizeBody * scale,
          .controlHeight = Style::controlHeight * scale,
          .glyphSize = Style::fontSizeBody * scale,
          .height = Style::controlHeight * scale,
          .onSelectionChanged = [pick = std::move(pick)](std::size_t index, std::string_view) { pick(index); },
      });
    }

    std::unique_ptr<Node> limitSelect(const SettingsGamesContext& ctx, const SettingsGamesContext::Game& game) {
      std::vector<std::string> limits{"", "off", "30", "40", "60", "90", "120", "144"};
      if (!std::ranges::contains(limits, game.limit)) { // picked beside the game, from the rates of its display
        limits.push_back(game.limit);
      }
      std::vector<std::string> labels;
      for (const std::string& limit : limits) {
        labels.push_back(
            limit.empty()      ? text("like-all")
                : limit == "off" ? text("no-limit")
                                 : i18n::tr("settings.games-page.at-most", "rate", limit)
        );
      }
      const auto selected = static_cast<std::size_t>(std::ranges::find(limits, game.limit) - limits.begin());
      return gameSelect(
          std::move(labels), selected, ctx.scale,
          [set = ctx.setLimit, id = game.appId, limits](std::size_t index) { set(id, limits[index]); }
      );
    }

    // The frame limit, then what the game's window rule keeps.
    std::unique_ptr<Node> gameControls(const SettingsGamesContext& ctx, const SettingsGamesContext::Game& game) {
      auto limit = limitSelect(ctx, game);
      if (!ctx.setTearing || !ctx.setShowFps) {
        return limit;
      }
      auto column = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP4 * ctx.scale});
      column->addChild(std::move(limit));
      column->addChild(gameSelect(
          {text("feel-like-all"), text("feel-smooth"), text("feel-fast")},
          !game.tearing ? 0U : *game.tearing ? 2U : 1U, ctx.scale,
          [set = ctx.setTearing, id = game.appId](std::size_t index) {
            set(id, index == 0 ? std::nullopt : std::optional(index == 2));
          }
      ));
      auto rate = ui::row(
          {.align = FlexAlign::Center, .gap = Tokens::spaceP8 * ctx.scale, .minHeight = Style::controlHeight * ctx.scale}
      );
      rate->addChild(ui::label({
          .text = text("show-rate"),
          .fontSize = Style::fontSizeBody * ctx.scale,
          .color = colorSpecFromRole(ColorRole::Label1),
          .maxLines = 2,
          .flexGrow = 1.0F,
      }));
      rate->addChild(ui::toggle({
          .checked = game.showFps,
          .scale = ctx.scale,
          .onChange = [set = ctx.setShowFps, id = game.appId](bool on) { set(id, on); },
      }));
      column->addChild(std::move(rate));
      return column;
    }

    void addGames(Flex& content, const SettingsGamesContext& ctx) {
      std::unique_ptr<Node> add;
      if (ctx.add) {
        add = ui::button({
            .text = text("add"),
            .glyph = "plus",
            .fontSize = Style::fontSizeBody * ctx.scale,
            .glyphSize = Tokens::sizeSymbolInline * ctx.scale,
            .variant = ButtonVariant::Default,
            .minHeight = Tokens::sizeControlS * ctx.scale,
            .paddingV = 0.0F,
            .paddingH = Tokens::spaceP12 * ctx.scale,
            .gap = Tokens::spaceP8 * ctx.scale,
            .radius = Style::scaledRadiusMd(ctx.scale),
            .onClick = ctx.add,
        });
      }
      content.addChild(pieces::heading(text("yours"), ctx.scale, std::move(add)));
      if (!ctx.addFailed.empty()) {
        content.addChild(pieces::note(ctx.addFailed, ctx.scale));
      }
      if (ctx.games.empty()) {
        content.addChild(pieces::note(text("none-yet"), ctx.scale));
        return;
      }
      auto grid = pieces::thirds(ctx.scale);
      for (const auto& game : ctx.games) {
        auto icon = ctx.icon ? ctx.icon(game.appId, Tokens::sizeSymbolL * ctx.scale) : nullptr;
        if (icon == nullptr) {
          icon = page_rows::symbol("device-gamepad-2", Tokens::sizeSymbol * ctx.scale, ColorRole::Label2);
        }
        auto forget = page_rows::iconButton(
            "x", i18n::tr("settings.games-page.forget", "game", game.title), ctx.scale,
            [forget = ctx.forget, id = game.appId] { forget(id); }
        );
        grid->addChild(pieces::app(std::move(icon), game.title, std::move(forget), gameControls(ctx, game), ctx.scale));
      }
      // One or two keep the width they have among more.
      for (std::size_t i = ctx.games.size(); i < 3; ++i) {
        grid->addChild(ui::column({}));
      }
      content.addChild(std::move(grid));
    }

  } // namespace

  void addSettingsGames(Flex& content, const SettingsGamesContext& ctx) {
    const float scale = ctx.scale;
    content.addChild(pieces::note(text("what"), scale));
    addFeel(content, ctx);
    addGames(content, ctx);

    auto card = group::card(scale);
    auto keys = makeChordButton(ctx.toolsChord, false, ColorRole::Label2, scale, ctx.openShortcuts);
    keys->setTabStop(true);
    keys->accessibleState().name = text("tools");
    auto tools = group::row(text("tools"), std::move(keys), scale);
    lead(*tools, "keyboard", scale);
    card->addChild(std::move(tools));
    const bool open = ctx.parts.open != nullptr && *ctx.parts.open == "game-bar";
    if (ctx.values) {
      std::string shown;
      for (const stats_pick::Metric metric : stats_pick::parse(ctx.values->keys)) {
        shown += (shown.empty() ? "" : ", ") + i18n::tr(stats_pick::nameKey(metric));
      }
      auto bar = group::link(
          text("in-bar"), std::move(shown), scale,
          [part = ctx.parts.open, rebuild = ctx.parts.rebuild] {
            if (part != nullptr) {
              *part = *part == "game-bar" ? std::string{} : "game-bar";
              rebuild();
            }
          }
      );
      lead(*bar, "layout-navbar", scale);
      card->addChild(std::move(bar));
    }
    group::rule(*card, scale);
    content.addChild(std::move(card));
    if (ctx.values && open) {
      auto under = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * scale, .fillWidth = true});
      // In place first: a full list puts its footnote beside the card.
      Flex& into = static_cast<Flex&>(*under->addChild(group::card(scale)));
      content.addChild(std::move(under));
      addStatsValueRows(into, *ctx.values);
    }
  }

} // namespace settings
