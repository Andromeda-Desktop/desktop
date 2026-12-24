#pragma once

#include "launcher/launcher_provider.h"
#include "system/desktop_entry.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

class ConfigService;
class CompositorPlatform;

class AppProvider : public LauncherProvider {
public:
  explicit AppProvider(ConfigService* config, CompositorPlatform* platform = nullptr);
  [[nodiscard]] static std::string actionResultId(std::string_view desktopEntryPath, std::string_view desktopActionId);

  [[nodiscard]] std::string_view defaultPrefix() const override { return ""; }
  [[nodiscard]] bool allowCustomPrefix() const override { return false; }
  [[nodiscard]] std::string_view id() const override { return "Applications"; }
  [[nodiscard]] std::string displayName() const override;
  [[nodiscard]] std::string_view defaultGlyphName() const override { return "app-window"; }
  [[nodiscard]] bool supportsGrid() const override { return true; }
  [[nodiscard]] bool trackUsage() const override { return true; }

  void initialize() override;
  void onLauncherOpened() override;

  [[nodiscard]] std::vector<LauncherCategory> categories() const override;
  [[nodiscard]] std::vector<LauncherResult> query(std::string_view text) const override;
  [[nodiscard]] std::optional<LauncherResult> resultById(const std::string& id) const override;

  bool activate(const LauncherResult& result) override;
  void selected(const LauncherResult& result) const override;
  [[nodiscard]] bool opensWindow(const LauncherResult& result) const override;
  // Launches on the output the launcher sits on, with the launcher's input surface for the activation token.
  // `fastGraphics` starts it on the fast graphics card this once.
  void launchEntry(const DesktopEntry& entry, const DesktopAction* action, bool fastGraphics = false);

private:
  void refreshEntriesIfNeeded() const;
  // The running app id of a plain open (no desktop action) whose app has a window open.
  [[nodiscard]] std::optional<std::string> openAppId(const LauncherResult& result) const;

  ConfigService* m_config = nullptr;
  CompositorPlatform* m_platform = nullptr;
  mutable std::vector<DesktopEntry> m_entries;
  mutable std::uint64_t m_entriesVersion = 0;
  // Desktop ids ("x.desktop") of the default apps, read again each time the launcher opens.
  mutable std::vector<std::string> m_defaultApps;
  mutable bool m_defaultAppsStale = true;
};
