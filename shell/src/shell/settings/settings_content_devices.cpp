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
    if (link == nullptr || link->devices().empty()) {
      group::Feature none{.glyph = "device-mobile", .on = false, .title = i18n::tr("settings.devices.none")};
      none.actions.push_back(openLink("settings.devices.pair"));
      group::feature(content, std::move(none), scale);
      return;
    }
    for (const LinkDevice& device : link->devices()) {
      const LinkStatus* status = link->status(device.id);
      std::string state = phone::connectionText(*link, device);
      if (status != nullptr) {
        if (const std::string battery = phone::batteryText(*status); !battery.empty()) {
          state += " · " + battery;
        }
      }
      group::Feature card{
          .glyph = phone::glyph(device, status),
          .on = device.connected,
          .title = device.name,
          .status = std::move(state),
          .statusRole = device.connected ? ColorRole::Success : ColorRole::Label2,
      };
      card.actions.push_back(openLink("settings.devices.open"));
      group::feature(content, std::move(card), scale);
    }
  }

} // namespace settings
