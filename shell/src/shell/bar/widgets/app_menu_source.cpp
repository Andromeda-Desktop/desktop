#include "shell/bar/widgets/app_menu_source.h"

#include "compositors/andromeda/andromeda_runtime.h"
#include "compositors/compositor_platform.h"
#include "dbus/appmenu/app_menu_registrar.h"
#include "dbus/appmenu/dbus_menu_client.h"
#include "dbus/session_bus.h"
#include "shell/bar/widgets/dsk_menu_client.h"
#include "shell/bar/widgets/gtk_menu_client.h"

#include <utility>

std::optional<WindowAppMenu> windowAppMenuAddress(
    const std::optional<WorkspaceWindow>& window, const AppMenuRegistrar* registrar, AppMenuMatch match
) {
  if (!window || window->windowId.empty()) {
    return std::nullopt;
  }
  if (window->appMenu) {
    return window->appMenu;
  }
  const auto xid = window->x11WindowId;
  if (!registrar || (xid == 0 && match == AppMenuMatch::ExactWindow)) {
    return std::nullopt;
  }
  auto menu = xid != 0 ? registrar->menuForWindow(xid, window->pid) : registrar->menuForProcess(window->pid);
  if (!menu) {
    return std::nullopt;
  }
  return WindowAppMenu{.service = std::move(menu->first), .path = std::move(menu->second)};
}

std::optional<WindowAppMenu>
focusedAppMenuAddress(const CompositorPlatform& platform, const AppMenuRegistrar* registrar) {
  const auto window = platform.menuWindow(platform.focusedCompositorWindowId().value_or(""));
  return windowAppMenuAddress(window, registrar, AppMenuMatch::AllowProcess);
}

std::string appMenuKey(const std::optional<WindowAppMenu>& address, bool hasBus) {
  if (!address.has_value()) {
    return {};
  }
  using Kind = WindowAppMenu::Kind;
  switch (address->kind) {
    case Kind::Dsk:
      return address->windowId.empty() ? std::string{}
                                       : "dsk\n" + address->windowId + "\n" + std::to_string(address->serial);
    case Kind::Gtk:
    case Kind::DbusMenu:
      if (!hasBus || address->service.empty() || address->path.empty()) {
        return {};
      }
      return std::string(address->kind == Kind::Gtk ? "gtk\n" : "dbusmenu\n") + address->service + "\n" + address->path
          + "\n" + address->applicationPath + "\n" + address->windowPath;
  }
  return {};
}

std::shared_ptr<AppMenuSource> openAppMenu(
    const WindowAppMenu& address, const CompositorPlatform& platform, SessionBus* bus, std::function<void()> onChanged,
    DbusMenuClient::Depth depth
) {
  using Kind = WindowAppMenu::Kind;
  switch (address.kind) {
    case Kind::Dsk:
      return std::make_shared<DskMenuClient>(platform.andromedaRuntime(), address.windowId, address.serial);
    case Kind::Gtk:
      return std::make_shared<GtkMenuClient>(
          bus->connection(), address.service, address.path, address.applicationPath, address.windowPath,
          std::move(onChanged)
      );
    case Kind::DbusMenu:
      return std::make_shared<DbusMenuClient>(bus->connection(), address.service, address.path, std::move(onChanged), depth);
  }
  return nullptr;
}
