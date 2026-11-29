#pragma once

#include "compositors/workspace_backend.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>

class AppMenuRegistrar;
class AppMenuSource;
class CompositorPlatform;
class SessionBus;

// The focused window's menu address: what the compositor reports, else the X11 registrar's entry; nullopt for none.
[[nodiscard]] std::optional<WindowAppMenu>
focusedAppMenuAddress(const CompositorPlatform& platform, const AppMenuRegistrar* registrar);

// Names one menu across updates; empty when `address` names no menu this shell can open (a D-Bus menu with no bus).
[[nodiscard]] std::string appMenuKey(const std::optional<WindowAppMenu>& address, bool hasBus);

// A client for `address`, whose appMenuKey is not empty. A D-Bus client calls `onChanged` after each load.
[[nodiscard]] std::shared_ptr<AppMenuSource> openAppMenu(
    const WindowAppMenu& address, const CompositorPlatform& platform, SessionBus* bus, std::function<void()> onChanged
);
