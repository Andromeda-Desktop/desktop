#pragma once

#include "launcher/launcher_provider.h"
#include "shell/settings/settings_registry.h"

class ConfigService;
class PanelManager;

class SettingsProvider final : public LauncherProvider {
public:
  SettingsProvider(PanelManager& panels, ConfigService& config,
                   std::function<settings::RegistryEnvironment()> environment)
      : m_panels(panels), m_config(config), m_environment(std::move(environment)) {}
  [[nodiscard]] std::string_view id() const override { return "Settings"; }
  [[nodiscard]] std::string displayName() const override;
  [[nodiscard]] std::string_view defaultPrefix() const override { return "settings"; }
  [[nodiscard]] bool defaultIncludeInGlobalSearch() const override { return true; }
  [[nodiscard]] std::string_view defaultGlyphName() const override { return "settings"; }
  [[nodiscard]] std::vector<LauncherResult> query(std::string_view text) const override;
  bool activate(const LauncherResult& result) override;
  void reset() override { m_registry.clear(); }

private:
  PanelManager& m_panels;
  ConfigService& m_config;
  std::function<settings::RegistryEnvironment()> m_environment;
  mutable std::vector<settings::SettingEntry> m_registry;
};

namespace launcher {
  [[nodiscard]] std::vector<LauncherResult> settingsResults(
      const std::vector<settings::SettingEntry>& registry, const Config& config, std::string_view text
  );
}
