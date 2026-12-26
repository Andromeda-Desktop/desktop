#include "shell/settings/settings_content_automation.h"

#include "i18n/i18n.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_pieces.h"
#include "ui/builders.h"
#include "ui/controls/flex.h"
#include "ui/style.h"

#include <algorithm>
#include <array>

namespace settings {

  std::string automationEventText(std::size_t hook) {
    return i18n::tr("settings.automation.when." + i18n::keySegment(std::string(kHookKinds[hook].key)));
  }

  std::string_view automationEventGlyph(std::size_t hook) {
    constexpr std::array<std::string_view, static_cast<std::size_t>(HookKind::Count)> kGlyphs{
        "rocket", "photo",   "palette",   "sun-moon",      "lock",          "lock-open",
        "logout", "refresh", "power",     "wifi",          "wifi-off",      "bluetooth",
        "bluetooth-off", "battery-charging", "battery-2", "plug", "battery", "bolt",
    };
    return kGlyphs[static_cast<std::size_t>(kHookKinds[hook].value)];
  }

  void addSettingsAutomation(Flex& content, const SettingsAutomationContext& ctx) {
    const float scale = ctx.scale;
    auto grid = pieces::pairs(scale);
    if (ctx.hooks != nullptr) {
      for (std::size_t hook = 0; hook < std::size(kHookKinds); ++hook) {
        const auto kind = static_cast<std::size_t>(kHookKinds[hook].value);
        const auto& commands = ctx.hooks->commands[kind];
        for (std::size_t i = 0; i < commands.size(); ++i) {
          auto acts = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale});
          acts->addChild(
              ui::toggle({
                  .checked = !std::ranges::contains(ctx.hooks->disabled[kind], commands[i]),
                  .scale = scale,
                  .onChange = [set = ctx.setEnabled, hook, command = commands[i]](bool on) { set(hook, command, on); },
              })
          );
          acts->addChild(page_rows::chevronButton(automationEventText(hook), scale, [open = ctx.openRule, hook, i] {
            open(hook, i);
          }));
          grid->addChild(
              pieces::app(
                  page_rows::symbol(automationEventGlyph(hook), Tokens::spaceP20 * scale, ColorRole::Label2),
                  automationEventText(hook), std::move(acts),
                  ui::label({
                      .text = i18n::tr("settings.automation.run", "command", commands[i]),
                      .fontSize = Style::fontSizeCaption * scale,
                      .color = colorSpecFromRole(ColorRole::Label2),
                      .maxLines = 1,
                      .ellipsize = TextEllipsize::End,
                  }),
                  scale
              )
          );
        }
      }
    }
    if (!grid->children().empty()) {
      content.addChild(std::move(grid));
    }
    content.addChild(
        pieces::line(
            "bolt", i18n::tr("settings.automation.add-hint"),
            page_rows::plainButton(
                i18n::tr("settings.automation.add"), ButtonVariant::Default, scale,
                [open = ctx.openRule] { open(std::nullopt, std::nullopt); }
            ),
            scale
        )
    );
    content.addChild(pieces::note(i18n::tr("settings.automation.footnote"), scale));
  }

} // namespace settings
