#pragma once

#include "core/timer_manager.h"
#include "launcher/launcher_provider.h"

#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

class CompositorPlatform;
struct WindowWorkspace;

namespace launcher {
  // One open window as a row needs it.
  struct WindowRow {
    std::string id;
    std::string title;
    std::string app; // the app's name, or its id when it has no desktop entry
    std::string appId;
    std::string workspace; // "Workspace 2"; empty when unknown
    bool minimized = false;
  };
  // Every word of `text` must be in the title, or in the app's name or id. A title match ranks above files and below an
  // app's own name; a window that only its app matches ranks under that. An empty text lists every window by title.
  // `mainSearch`: apps are listed beside the windows. The shell's own window (Settings) is left out there, because its
  // app's row has the same name and brings the open window up.
  [[nodiscard]] std::vector<LauncherResult>
  windowResults(const std::vector<WindowRow>& rows, std::string_view text, bool mainSearch = false);
  // "Workspace 2" or its own name; with the output when the window could also leave its output.
  [[nodiscard]] std::string workspaceTitle(const WindowWorkspace& workspace, bool withOutput);
} // namespace launcher

// Open windows from every output and workspace. A result switches to its window, on whatever workspace it is.
class WindowProvider : public LauncherProvider {
public:
  explicit WindowProvider(CompositorPlatform* platform);

  [[nodiscard]] std::string_view defaultPrefix() const override { return "win"; }
  [[nodiscard]] std::string_view id() const override { return "Windows"; }
  [[nodiscard]] std::string displayName() const override;
  [[nodiscard]] std::string_view defaultGlyphName() const override { return "app-window"; }
  [[nodiscard]] bool supportsGrid() const override { return false; }

  [[nodiscard]] bool defaultIncludeInGlobalSearch() const override { return true; }

  [[nodiscard]] std::vector<LauncherResult> query(std::string_view text) const override { return search(text, true); }
  [[nodiscard]] std::vector<LauncherResult> queryPrefixed(std::string_view text) const override {
    return search(text, false);
  }
  void reset() override { m_apps.clear(); }

  void setResultsChangedCallback(std::function<void()> callback) override { m_onResultsChanged = std::move(callback); }
  bool activate(const LauncherResult& result) override;
  [[nodiscard]] std::vector<LauncherAction> actions(const LauncherResult& result) const override;
  LauncherActionOutcome runAction(const LauncherResult& result, std::string_view actionId) override;

private:
  struct App {
    std::string name;
    std::string icon;
    std::string iconPath;
  };
  [[nodiscard]] std::vector<LauncherResult> search(std::string_view text, bool mainSearch) const;
  // The desktop entry scan is too slow for every window on every key: kept while the launcher is open.
  const App& appFor(const std::string& appId) const;

  CompositorPlatform* m_platform = nullptr;
  std::function<void()> m_onResultsChanged;
  LauncherActionOutcome refreshSoon();

  mutable std::unordered_map<std::string, App> m_apps;
  Timer m_afterChange;
};
