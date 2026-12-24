#pragma once

#include "launcher/launcher_provider.h"

#include "shell/control_center/shortcut_registry.h"
#include "shell/control_center/shortcut_services.h"

#include <unordered_map>

class PanelManager;
class ControlCenterPanel;
class ConfigService;

// Lists every panel PanelManager knows about (built-in or plugin-registered),
// plus Control Center's currently-visible tabs as their own rows, and toggles
// whichever one is selected. Names/glyphs come from panel_catalog; ids in
// shell.launcher.panels.ignored are left out.
class PanelProvider : public LauncherProvider {
public:
  PanelProvider(PanelManager* panelManager, ControlCenterPanel* controlCenterPanel, ConfigService* config,
                ShortcutServices shortcuts = {});

  [[nodiscard]] std::string_view defaultPrefix() const override { return "pan"; }
  [[nodiscard]] std::string_view id() const override { return "Panels"; }
  [[nodiscard]] std::string displayName() const override;
  [[nodiscard]] std::string_view defaultGlyphName() const override { return "rectangle"; }
  [[nodiscard]] bool defaultIncludeInGlobalSearch() const override { return true; }
  void setResultsChangedCallback(std::function<void()> callback) override { m_changed = std::move(callback); }
  [[nodiscard]] bool supportsGrid() const override { return false; }
  [[nodiscard]] bool trackUsage() const override { return true; }

  [[nodiscard]] std::vector<LauncherResult> query(std::string_view text) const override;

  [[nodiscard]] std::vector<LauncherResult> queryPrefixed(std::string_view text) const override;
  [[nodiscard]] std::optional<LauncherResult> resultById(const std::string& id) const override;

  bool activate(const LauncherResult& result) override;
  [[nodiscard]] std::vector<LauncherAction> actions(const LauncherResult& result) const override;
  LauncherActionOutcome runAction(const LauncherResult& result, std::string_view actionId) override;
  [[nodiscard]] std::optional<LauncherControl> control(const LauncherResult& result) const override;
  bool setControl(const LauncherResult& result, double value) override;
  void reset() override { m_expected.clear(); }

private:
  [[nodiscard]] std::vector<LauncherResult> panels(std::string_view text, bool prefixed) const;
  // The Control Center's switches: "wifi" finds one, "wifi off" also says what Enter does.
  void addToggles(std::vector<LauncherResult>& results, const std::string& query) const;
  [[nodiscard]] Shortcut* toggleFor(const LauncherResult& result) const;
  [[nodiscard]] bool toggleOn(const Shortcut& shortcut) const;
  // Switches flipped since the launcher opened: a radio reports its new state a moment later.
  mutable std::unordered_map<std::string, bool> m_expected;
  std::vector<std::unique_ptr<Shortcut>> m_shortcuts;
  std::function<void()> m_changed;
  PanelManager* m_panelManager = nullptr;
  ControlCenterPanel* m_controlCenterPanel = nullptr;
  ConfigService* m_config = nullptr;
};
