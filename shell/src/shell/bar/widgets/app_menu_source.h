#pragma once

#include "compositors/workspace_backend.h"
#include "shell/bar/widgets/dbus_menu_client.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>

class AppMenuRegistrar;
class CompositorPlatform;
class SessionBus;

enum class AppMenuMatch { ExactWindow, AllowProcess };

[[nodiscard]] std::optional<WindowAppMenu> windowAppMenuAddress(
    const std::optional<WorkspaceWindow>& window, const AppMenuRegistrar* registrar, AppMenuMatch match
);

[[nodiscard]] std::optional<WindowAppMenu>
focusedAppMenuAddress(const CompositorPlatform& platform, const AppMenuRegistrar* registrar);

// Names one menu across updates; empty when `address` names no menu this shell can open (a D-Bus menu with no bus).
[[nodiscard]] std::string appMenuKey(const std::optional<WindowAppMenu>& address, bool hasBus);

// A client for `address`, whose appMenuKey is not empty. A D-Bus client calls `onChanged` after each load.
[[nodiscard]] std::shared_ptr<AppMenuSource> openAppMenu(
    const WindowAppMenu& address, const CompositorPlatform& platform, SessionBus* bus, std::function<void()> onChanged,
    DbusMenuClient::Depth depth = DbusMenuClient::Depth::Tree
);
