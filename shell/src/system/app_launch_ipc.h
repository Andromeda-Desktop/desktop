#pragma once

#include "app_catalog/desktop_entry.h"

#include <expected>
#include <optional>
#include <string>

class CompositorPlatform;
class ConfigService;
class IpcService;
class ShellWaylandConnection;

struct DefaultAppChoice {
  DesktopEntry entry;
  // Opens a new window, where the app offers that.
  std::optional<DesktopAction> action;
};

// The app of a category (terminal, files, browser, mail, editor), else the answer that says why there is none.
[[nodiscard]] std::expected<DefaultAppChoice, std::string> resolveDefaultApp(const std::string& category);

// `andromeda-shell msg app-launch` and `default-app-open`.
void registerAppLaunchIpc(
    IpcService& ipc, const ConfigService& config, ShellWaylandConnection& wayland, const CompositorPlatform& platform
);
