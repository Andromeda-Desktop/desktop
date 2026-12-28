#pragma once

#include "app_catalog/desktop_entry.h"
#include "shell/panel/panel.h"

#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

class AccountsService;
class AsyncTextureCache;
class ConfigService;
class LauncherProvider;
class SettingsControl;
class ThumbnailService;

// Public face of the launcher for the rest of the shell; launcher_panel.h stays private to this folder and its tests.
class Launcher : public Panel {
public:
  virtual void addProvider(std::unique_ptr<LauncherProvider> provider) = 0;
  virtual void clearDynamicProviders() = 0;
  virtual void clearProvidersWithIdPrefix(std::string_view prefix) = 0;
  // Restricts the next open to one provider (dmenu session); cleared on close.
  virtual void setScopedProvider(std::string_view providerId, std::string_view placeholder = {}) = 0;
  // Runs a result without opening the launcher; false when it is gone.
  virtual bool runResult(std::string_view providerId, const std::string& id) = 0;

  virtual void clearUsage() = 0;
  virtual void syncUsageOrderingState() = 0;

  // Called after close when activation copied text from a provider that supports auto-paste.
  virtual void setCopiedActivationCallback(std::function<void(bool isImage)> callback) = 0;
  virtual void setOnAppLaunchCallback(std::function<void()> callback) = 0;
  struct DefaultApp {
    DesktopEntry entry;
    std::optional<DesktopAction> action;
  };
  // The default Files app and the action that opens a new window of it, for the Start footer's folder button.
  virtual void setDefaultFilesResolver(std::function<std::optional<DefaultApp>()> resolver) = 0;
  // Open windows of the app behind a desktop entry path; none hides Quit.
  virtual void setWindowCounter(std::function<std::size_t(const std::string&)> counter) = 0;
  // Closes every window of the app behind a desktop entry path; `force` ends the app at once.
  virtual void setQuitAppCallback(std::function<void(const std::string& entryPath, bool force)> callback) = 0;
  virtual void setThumbnails(ThumbnailService& thumbnails) = 0;
  // The compositor's shortcuts, for "Set Key"; nullptr when it reports none.
  virtual void setCompositorKeys(std::function<SettingsControl*()> compositor) = 0;
  virtual void setAddToDesktopCallback(std::function<void(const std::filesystem::path&)> callback) = 0;
};

[[nodiscard]] std::unique_ptr<Launcher>
createLauncher(ConfigService* config, AccountsService* accounts, AsyncTextureCache* asyncTextures);
