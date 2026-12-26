#include "shell/settings/settings_content_devices.h"

#include "dbus/link/link_service.h"
#include "i18n/i18n.h"
#include "shell/phone/phone_state.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_pieces.h"
#include "ui/builders.h"
#include "ui/controls/flex.h"
#include "ui/style.h"

namespace settings {

  void addSettingsDevices(Flex& content, const LinkService* link, float scale) {
    const auto openLink = [scale] {
      return page_rows::plainButton(i18n::tr("settings.devices.open"), ButtonVariant::Default, scale, [] {
        LinkService::openApp();
      });
    };
    if (link == nullptr || link->devices().empty()) {
      content.addChild(pieces::line("device-mobile", i18n::tr("settings.devices.none"), openLink(), scale));
      return;
    }
    auto phones = pieces::pairs(scale);
    for (const LinkDevice& device : link->devices()) {
      const LinkStatus* status = link->status(device.id);
      auto foot = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale, .fillWidth = true});
      foot->addChild(
          ui::label({
              .text = phone::connectionText(*link, device),
              .fontSize = Style::fontSizeCaption * scale,
              .color = colorSpecFromRole(ColorRole::Label2),
              .maxLines = 1,
              .ellipsize = TextEllipsize::End,
              .flexGrow = 1.0F,
          })
      );
      if (status != nullptr) {
        foot->addChild(pieces::amountWord(phone::batteryText(*status), scale));
      }
      phones->addChild(
          pieces::app(
              page_rows::symbol(
                  phone::glyph(device, status), Tokens::spaceP20 * scale,
                  device.connected ? ColorRole::AccentText : ColorRole::Label2
              ),
              device.name, openLink(), std::move(foot), scale
          )
      );
    }
    content.addChild(std::move(phones));
  }

} // namespace settings
