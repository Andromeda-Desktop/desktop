#include "config/config_service.h"
#include "core/shared_worker.h"
#include "dbus/system_bus.h"
#include "i18n/i18n.h"
#include "shell/settings/settings_content_datetime.h"
#include "shell/settings/settings_content_language.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_pages.h"
#include "shell/settings/settings_window.h"

void SettingsWindow::addLanguageContent(
    float scale, const std::function<settings::SettingsContentContext()>& contentContext
) {
  if (m_buildPart != "language") {
    return;
  }
  if (m_localeService == nullptr && m_systemBus != nullptr) {
    m_localeService = std::make_unique<LocaleService>(*m_systemBus, [this]() { onLanguageChanged(); });
  }
  if (!m_xkbCatalog.has_value()) {
    m_xkbCatalog = xkb::loadCatalog();
  }
  if (!m_localeNamesRequested) {
    m_localeNamesRequested = true;
    SharedWorker::instance().post<std::vector<std::pair<std::string, std::string>>>(
        std::weak_ptr<void>(m_aliveGuard), [] { return settings::loadLocaleNames(); },
        [this](std::vector<std::pair<std::string, std::string>> names) {
          m_localeNames = std::move(names);
          if (isOpen() && pageHasPart("language")) {
            requestContentRebuild();
          }
        }
    );
  }
  settings::SettingsControlFactory factory(contentContext());
  settings::addSettingsLanguage(
      *m_contentContainer,
      settings::SettingsLanguageContext{
          .scale = scale,
          .rows = shownRows(),
          .factory = &factory,
          .locale = m_localeService.get(),
          .catalog = &*m_xkbCatalog,
          .locales = m_localeNames,
          .setLocale =
              [this](std::vector<std::string> assignments) {
                if (m_localeService != nullptr) {
                  m_localeService->setLocale(assignments);
                }
              },
          .setX11Layout =
              [this](std::string layout, std::string variant) {
                if (m_localeService != nullptr) {
                  m_localeService->setX11Keyboard(layout, "", variant, "", /*convert=*/true);
                }
              },
          .openKeyboard = [this] { navigateTo("keyboard"); },
          .parts = openParts(),
      }
  );
  // The weather's rows belong to the date and time part.
  std::vector<const settings::SettingEntry*> weather;
  for (const auto& entry : m_settingsRegistry) {
    if (settings::settingsPartForEntry(entry).id == "date-time"
        && (!entry.visibleWhen || (m_config != nullptr && entry.visibleWhen(m_config->config())))) {
      weather.push_back(&entry);
    }
  }
  settings::addSettingsWeather(
      *m_contentContainer, factory, std::move(weather), [this] { navigateTo("privacy"); }
  );
}

void SettingsWindow::onLanguageChanged() { requestContentRebuild(); }
