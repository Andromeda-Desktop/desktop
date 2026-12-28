#pragma once

#include <memory>

class ConfigService;
class SessionBus;
class SettingsPortal;
struct LiveAppearance;

namespace noctalia::theme {
  class ThemeService;
}

// What apps read of the shell's settings, through the Settings portal: light or dark, accent, sizes, language, glass.
class AppSettings {
public:
  AppSettings(ConfigService& config, const noctalia::theme::ThemeService& theme);
  ~AppSettings();
  AppSettings(const AppSettings&) = delete;
  AppSettings& operator=(const AppSettings&) = delete;

  // Before the theme is applied, so that apps wait for the first values. Without the portal the rest does nothing.
  void open(SessionBus& bus);
  // Publishes everything once the theme is applied, and follows the settings from then on.
  void start();
  void onThemeResolved(bool dark);
  void onAppearanceChanged(const LiveAppearance& appearance);

private:
  void stageColors(bool dark);
  void stageAccent();
  void publishSettings();

  ConfigService& m_config;
  const noctalia::theme::ThemeService& m_theme;
  std::unique_ptr<SettingsPortal> m_portal;
};
