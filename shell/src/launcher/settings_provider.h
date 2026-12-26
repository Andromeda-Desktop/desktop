#pragma once

#include "core/timer_manager.h"
#include "launcher/launcher_provider.h"
#include "shell/settings/quick_setting.h"
#include "shell/settings/settings_registry.h"

#include <memory>
#include <unordered_map>
#include <variant>

class ConfigService;
class PanelManager;

class SettingsProvider final : public LauncherProvider {
public:
  struct Hooks {
    std::function<settings::RegistryEnvironment()> environment;
    // Commits a change to the config and the compositor; false when the config refused it. Unset: every setting opens
    // the Settings window.
    std::function<bool(settings::SettingWrite)> write;
    // A change that did not land, with the setting's title.
    std::function<void(const std::string&)> failed;
  };

  SettingsProvider(PanelManager& panels, ConfigService& config, Hooks hooks)
      : m_panels(panels), m_config(config), m_hooks(std::move(hooks)) {}
  [[nodiscard]] std::string_view id() const override { return "Settings"; }
  [[nodiscard]] std::string displayName() const override;
  [[nodiscard]] std::string_view defaultPrefix() const override { return "settings"; }
  [[nodiscard]] bool defaultIncludeInGlobalSearch() const override { return true; }
  [[nodiscard]] std::string_view defaultGlyphName() const override { return "settings"; }
  [[nodiscard]] std::vector<LauncherResult> query(std::string_view text) const override;
  [[nodiscard]] std::optional<LauncherResult> resultById(const std::string& id) const override;
  // Opens the Settings window at the result; a result with a control changes through setControl() instead.
  bool activate(const LauncherResult& result) override;
  [[nodiscard]] std::vector<LauncherAction> actions(const LauncherResult& result) const override;
  LauncherActionOutcome runAction(const LauncherResult& result, std::string_view actionId) override;
  [[nodiscard]] std::optional<LauncherControl> control(const LauncherResult& result) const override;
  bool setControl(const LauncherResult& result, double value) override;
  void endControl(const LauncherResult& result, bool keep) override;
  void setResultsChangedCallback(std::function<void()> callback) override { m_changed = std::move(callback); }
  void onLauncherOpened() override;
  void reset() override;

  // The compositor sent its settings again; `failure` is why it refused the last change, if it did.
  void onCompositorSettings(const std::string& failure);

private:
  using Value = std::variant<double, std::string>;
  struct Level {
    std::string key;
    double before = 0.0;
    bool customized = false;
  };

  void buildRegistry() const;
  [[nodiscard]] settings::SettingEntry* entryFor(const LauncherResult& result) const;
  [[nodiscard]] bool customized(const settings::SettingEntry& entry) const;
  // Shows `value` now and commits it on the next main loop turn, outside the row's own event.
  void change(settings::SettingEntry& entry, Value value);
  void commitLevel();
  void sendReset(const settings::SettingEntry& entry);
  void sendLater(const settings::SettingEntry& entry, settings::SettingWrite write);
  void send(settings::SettingWrite write, std::string key, std::string title);

  PanelManager& m_panels;
  ConfigService& m_config;
  Hooks m_hooks;
  std::function<void()> m_changed;
  mutable std::vector<settings::SettingEntry> m_registry;
  Timer m_warmUp;
  // Values changed here since the launcher opened. Rows show them until the config or the compositor has caught up.
  std::unordered_map<std::string, Value> m_shown;
  std::optional<Level> m_level;
  Timer m_levelCommit;
  std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
};

namespace launcher {
  // `changeable`: rows carry their control, so they can be changed in place.
  [[nodiscard]] std::vector<LauncherResult> settingsResults(
      const std::vector<settings::SettingEntry>& registry, const Config& config, std::string_view text,
      bool changeable = false
  );
  [[nodiscard]] std::optional<LauncherControl> settingControl(const settings::SettingEntry& entry);
}
