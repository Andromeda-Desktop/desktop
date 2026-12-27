#include "shell/settings/settings_content_services.h"

#include "i18n/i18n.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_row_pieces.h"
#include "ui/builders.h"
#include "ui/controls/flex.h"
#include "ui/style.h"

#include <string_view>
#include <utility>

namespace settings {
  namespace {

    std::string text(std::string_view key) { return i18n::tr("settings.services-page." + std::string(key)); }

  } // namespace

  void addSettingsServices(Flex& content, const SettingsServicesContext& ctx) {
    const float scale = ctx.scale;

    const RowPieces page(*ctx.factory, ctx.rows);
    auto top = pieces::pairs(scale);
    page.line(*top, page.row("shell.automount_drives"), text("drives"), "device-usb");
    if (auto android = ctx.androidApps ? ctx.androidApps() : nullptr; android != nullptr) {
      top->addChild(std::move(android));
    }
    content.addChild(std::move(top));

    content.addChild(pieces::heading(text("background"), scale));
    auto background = pieces::pairs(scale);
    for (const auto& app : ctx.background) {
      auto line = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale, .fillWidth = true});
      auto icon = ctx.appIcon ? ctx.appIcon(app.icon, Tokens::spaceP20 * scale) : nullptr;
      line->addChild(
          icon != nullptr ? std::move(icon)
                          : page_rows::symbol("app-window", Tokens::spaceP20 * scale, ColorRole::Label2)
      );
      line->addChild(page_rows::title(app.label, scale));
      if (app.startsAtLogin) {
        line->addChild(pieces::amountWord(text("starts-at-login"), scale));
      }
      line->addChild(
          ui::toggle({
              .checked = app.allowed,
              .scale = scale,
              .onChange = [set = ctx.setBackground, id = app.id](bool on) { set(id, on); },
          })
      );
      background->addChild(pieces::line({}, {}, std::move(line), scale));
    }
    if (background->children().empty()) {
      content.addChild(pieces::note(text(ctx.backgroundLoaded ? "background-none" : "loading"), scale));
    } else {
      content.addChild(std::move(background));
      content.addChild(pieces::note(text("background-footnote"), scale));
    }

    content.addChild(pieces::heading(text("media"), scale));
    auto players = pieces::pairs(scale);
    for (const auto& player : ctx.players) {
      players->addChild(
          pieces::line(
              "player-play", player.label,
              ui::toggle({.checked = player.shown, .scale = scale, .onChange = player.setShown}), scale
          )
      );
    }
    if (players->children().empty()) {
      content.addChild(pieces::note(text(ctx.playersLoaded ? "players-none" : "loading"), scale));
    } else {
      content.addChild(std::move(players));
      content.addChild(pieces::note(text("media-footnote"), scale));
    }
  }

} // namespace settings
