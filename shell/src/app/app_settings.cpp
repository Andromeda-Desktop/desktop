#include "app/app_settings.h"

#include "capture/picture_text_settings.h"
#include "config/accessibility_settings.h"
#include "config/config_service.h"
#include "config/locale_settings.h"
#include "config/look_settings.h"
#include "config/config_types.h"
#include "config/theme_settings.h"
#include "core/log.h"
#include "dbus/portal/settings_portal.h"
#include "dbus/session_bus.h"
#include "notes/notes_settings.h"
#include "theme/live_appearance_sync.h"
#include "theme/theme_service.h"
#include "time/time_format.h"

#include <sdbus-c++/Error.h>
#include <tuple>

namespace {
  constexpr Logger kLog("app");
} // namespace

AppSettings::AppSettings(ConfigService& config, const noctalia::theme::ThemeService& theme)
    : m_config(config), m_theme(theme) {}

AppSettings::~AppSettings() = default;

void AppSettings::open(SessionBus& bus) {
  try {
    m_portal = std::make_unique<SettingsPortal>(bus);
  } catch (const sdbus::Error& e) {
    kLog.warn("settings portal disabled: {}", e.what());
  }
}

void AppSettings::start() {
  if (m_portal == nullptr) {
    return;
  }
  stageColors(!m_theme.isLightMode());
  publishSettings();
  m_config.addReloadCallback(
      [](const ConfigChangeSet& change) {
        return change.changed([](const Config& config) {
          return std::tie(
              accessibilitySettings(config).uiScale, accessibilitySettings(config).textScale,
              lookSettings(config).cornerRadiusScale, localeSettings(config).lang, localeSettings(config).timeFormat,
              notesSettings(config).reminders, pictureTextSettings(config).keepLineBreaks,
              pictureTextSettings(config).selectInViewer
          );
        });
      },
      [this] { publishSettings(); }, "app-settings"
  );
}

void AppSettings::onThemeResolved(bool dark) {
  if (m_portal != nullptr) {
    stageColors(dark);
    m_portal->publish();
  }
}

void AppSettings::onAppearanceChanged(const LiveAppearance& appearance) {
  if (m_portal == nullptr) {
    return;
  }
  stageAccent();
  m_portal->setHighContrast(appearance.increaseContrast);
  m_portal->setReducedMotion(appearance.reduceMotion);
  m_portal->setAnimationSpeed(appearance.animationEnabled ? appearance.animationSpeed : 0.0);
  m_portal->setGlass(appearance.glass, appearance.blurEnabled);
  m_portal->setButtonsLeft(appearance.titleBarButtonsLeft);
  m_portal->setButtonStyle(appearance.titleBarStyle);
  m_portal->publish();
}

void AppSettings::stageColors(bool dark) {
  m_portal->setDark(dark);
  m_portal->setPureBlack(themeSettings(m_config.config()).pureBlackDark);
  stageAccent();
}

void AppSettings::stageAccent() {
  const auto accent = m_theme.toolkitColors().accent;
  m_portal->setAccent(accent.r, accent.g, accent.b);
}

void AppSettings::publishSettings() {
  const auto& config = m_config.config();
  const AccessibilityConfig& accessibility = accessibilitySettings(config);
  m_portal->setScales(accessibility.uiScale, accessibility.textScale, lookSettings(config).cornerRadiusScale);
  m_portal->setLanguage(localeSettings(config).lang);
  m_portal->setClock(formatIs24Hour(localeSettings(config).timeFormat));
  m_portal->setNoteReminders(notesSettings(config).reminders);
  const PictureTextConfig& pictureText = pictureTextSettings(config);
  m_portal->setPictureText(pictureText.keepLineBreaks, pictureText.selectInViewer);
  m_portal->publish();
}
