#include "shell/settings/android_model.h"
#include "shell/settings/settings_content_android.h"
#include "shell/settings/settings_content_devices.h"
#include "shell/settings/settings_window.h"

void SettingsWindow::addDevicesContent(float scale) {
  if (m_buildPart != "devices") {
    return;
  }
  settings::addSettingsDevices(*m_contentContainer, m_linkProvider ? m_linkProvider() : nullptr, scale);
}

void SettingsWindow::onPhonesChanged() {
  if (isOpen() && pageHasPart("devices") && m_searchQuery.empty()) {
    requestContentRebuild();
  }
  if (m_android != nullptr) {
    m_android->onPhonesChanged();
    if (androidShown() && settings::android_page::owns(m_detail)) {
      requestContentRebuild(); // an icon of an app came
    }
  }
}
