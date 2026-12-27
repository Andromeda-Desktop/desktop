#include "shell/settings/settings_content_devices.h"

#include "dbus/link/link_service.h"
#include "i18n/i18n.h"
#include "shell/phone/phone_state.h"
#include "shell/settings/settings_group.h"
#include "shell/settings/settings_row_pieces.h"
#include "ui/builders.h"
#include "ui/controls/flex.h"
#include "ui/style.h"

namespace settings {

  void addSettingsDevices(Flex& content, const LinkService* link, float scale) {
    const auto openLink = [scale](const char* key) {
      return group::button(i18n::tr(key), ButtonVariant::Default, scale, [] { LinkService::openApp(); });
    };
    auto card = group::card(scale);
    if (link == nullptr || link->devices().empty()) {
      auto none = group::row(i18n::tr("settings.devices.none"), openLink("settings.devices.pair"), scale);
      lead(*none, "device-mobile", scale);
      card->addChild(std::move(none));
    } else {
      for (const LinkDevice& device : link->devices()) {
        const LinkStatus* status = link->status(device.id);
        std::string state = phone::connectionText(*link, device);
        if (status != nullptr) {
          if (const std::string battery = phone::batteryText(*status); !battery.empty()) {
            state += " · " + battery;
          }
        }
        auto row = group::row(device.name, openLink("settings.devices.open"), scale, std::move(state));
        lead(*row, phone::glyph(device, status), scale);
        card->addChild(std::move(row));
      }
    }
    group::rule(*card, scale);
    content.addChild(std::move(card));
  }

} // namespace settings
