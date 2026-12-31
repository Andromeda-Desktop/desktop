#pragma once

#include "launcher/launcher_provider.h"

#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

// A Control Center page a row can open.
struct PanelTab {
  std::string key;
  std::string title;
  std::string glyph;
};

// A Control Center switch as it stands when asked.
struct PanelSwitch {
  std::string id;
  std::string title;
  // The tile's own name, also searched.
  std::string name;
  std::string subtitle;
  std::string glyph;
  bool enabled = false;
  bool on = false;
  std::function<void()> click;
};

// Lists every panel the hooks name (built-in or plugin-registered),
// plus Control Center's currently-visible tabs as their own rows, and toggles
// whichever one is selected. Names/glyphs come from panel_catalog; ids in
// shell.launcher.panels.ignored are left out.
class PanelProvider : public LauncherProvider {
public:
  // Unset: no rows of that kind.
  struct Hooks {
    std::function<std::vector<PanelTab>()> tabs;
    std::function<std::vector<PanelSwitch>()> switches;
    std::function<std::vector<std::string>()> panelIds;
    // A pick of a panel, with the context it opens in (a Control Center tab).
    std::function<void(std::string panelId, std::string context)> open;
  };

  explicit PanelProvider(Hooks hooks);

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
  [[nodiscard]] std::optional<PanelSwitch> toggleFor(const LauncherResult& result) const;
  [[nodiscard]] bool toggleOn(const PanelSwitch& toggle) const;
  // Switches flipped since the launcher opened: a radio reports its new state a moment later.
  mutable std::unordered_map<std::string, bool> m_expected;
  Hooks m_hooks;
  std::function<void()> m_changed;
};
