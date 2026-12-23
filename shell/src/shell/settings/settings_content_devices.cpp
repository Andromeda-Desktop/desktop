#include "shell/settings/settings_content_devices.h"

#include "dbus/link/link_service.h"
#include "i18n/i18n.h"
#include "shell/settings/settings_page_rows.h"
#include "ui/controls/flex.h"

namespace settings {

  void addSettingsDevices(Flex& content, float scale) {
    Flex* card = page_rows::addCard(content, scale);
    Flex* row = page_rows::addTwoLineRow(
        *card, "device-mobile", i18n::tr("settings.devices.phones"), i18n::tr("settings.devices.phones-hint"), scale
    );
    row->addChild(page_rows::plainButton(i18n::tr("settings.devices.open"), ButtonVariant::Default, scale, [] {
      LinkService::openApp();
    }));
  }

} // namespace settings
