#pragma once

#include "app_catalog/desktop_entry.h"
#include "launcher/launcher_provider.h"
#include "launcher/provider_roles.h"
#include "ui/dialogs/layer_popup_host.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

class ConfigService;
class CompositorPlatform;

class AppProvider : public LauncherProvider, public LauncherAppRole {
public:
  // The launcher's surface while it is open: a launch takes its output and its token from there.
  using SurfaceContext = std::function<std::optional<LayerPopupParentContext>()>;

  // `surface` is asked only with a platform.
  AppProvider(ConfigService* config, CompositorPlatform* platform, SurfaceContext surface);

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
  void launchEntry(const DesktopEntry& entry, const DesktopAction* action, bool fastGraphics = false) override;

private:
  void refreshEntriesIfNeeded() const;
  // The running app id of a plain open (no desktop action) whose app has a window open.
  [[nodiscard]] std::optional<std::string> openAppId(const LauncherResult& result) const;

  ConfigService* m_config = nullptr;
  CompositorPlatform* m_platform = nullptr;
  SurfaceContext m_surface;
  mutable std::vector<DesktopEntry> m_entries;
  mutable std::uint64_t m_entriesVersion = 0;
  // Desktop ids ("x.desktop") of the default apps, read again each time the launcher opens.
  mutable std::vector<std::string> m_defaultApps;
  mutable bool m_defaultAppsStale = true;
};
