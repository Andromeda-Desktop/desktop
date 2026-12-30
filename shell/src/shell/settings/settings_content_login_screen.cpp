#include "shell/settings/settings_content_login_screen.h"

#include "i18n/i18n.h"
#include "shell/settings/settings_group.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_selection_style.h"
#include "system/display_manager.h"
#include "ui/builders.h"
#include "ui/style.h"

#include <algorithm>
#include <cstddef>
#include <optional>

namespace settings {

  void addSettingsLoginScreen(Flex& content, const SettingsLoginScreenContext& ctx) {
    if (ctx.screens.empty()) {
      return;
    }
    const float scale = ctx.scale;
    std::vector<std::string> labels;
    std::vector<std::string> units;
    std::optional<std::size_t> selected;
    for (const auto& [unit, name] : ctx.screens) {
      if (unit == ctx.active) {
        selected = units.size();
      }
      units.push_back(unit);
      labels.push_back(name);
    }
    const std::string inUse = selected ? labels[*selected] : i18n::tr("settings.login-screen.none");

    Flex& card = group::add(content, i18n::tr("settings.users.login-screen"), scale);
    if (units.size() < 2 && selected) {
      card.addChild(
          group::row(
              i18n::tr("settings.login-screen.in-use"),
              ui::label(
                  {.text = inUse,
                   .fontSize = Style::fontSizeBody * scale,
                   .color = colorSpecFromRole(ColorRole::Label2)}
              ),
              scale
          )
      );
    } else {
      card.addChild(
          group::row(
              i18n::tr("settings.login-screen.in-use"),
              ui::select({
                  .options = std::move(labels),
                  .selectedIndex = selected,
                  .clearSelection = !selected.has_value(),
                  .fontSize = Style::fontSizeBody * scale,
                  .controlHeight = Style::controlHeight * scale,
                  .glyphSize = Style::fontSizeBody * scale,
                  .width = metrics::kSelectWidth * scale,
                  .height = Style::controlHeight * scale,
                  .onSelectionChanged =
                      [set = ctx.switchTo, units](std::size_t index, std::string_view) {
                        if (index < units.size()) {
                          set(units[index]);
                        }
                      },
              }),
              scale
          )
      );
    }
    if (ctx.active != display_manager::kAndromedaUnit) {
      card.addChild(
          group::row(
              i18n::tr("setup-wizard.login-row"),
              group::button(
                  i18n::tr("settings.login-screen.use"), ButtonVariant::Primary, scale,
                  [set = ctx.switchTo] { set(display_manager::kAndromedaUnit); }
              ),
              scale, i18n::tr("settings.login-screen.use-why", "name", inUse)
          )
      );
    }
    group::rule(card, scale);
    if (!ctx.status.empty()) {
      content.addChild(pieces::note(ctx.status, scale, ctx.error ? ColorRole::DangerText : ColorRole::Label2));
    }
  }

} // namespace settings
