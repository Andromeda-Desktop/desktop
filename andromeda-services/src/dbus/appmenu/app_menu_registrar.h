#pragma once

#include "dbus/name_owner_watch.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>

class SessionBus;

namespace sdbus {
  class IObject;
}

class AppMenuRegistrar {
public:
  explicit AppMenuRegistrar(SessionBus& bus);
  ~AppMenuRegistrar();

  AppMenuRegistrar(const AppMenuRegistrar&) = delete;
  AppMenuRegistrar& operator=(const AppMenuRegistrar&) = delete;

  // The (service, menu object path) the newest registration of an X11 window id names. A sandboxed app's counts only for
  // a window of its own sandbox (`windowPid`, 0 when unknown), so it cannot put its menu on another app's window.
  [[nodiscard]] std::optional<std::pair<std::string, std::string>>
  menuForWindow(std::uint32_t windowId, std::int32_t windowPid = 0) const;
  // The one menu a process, or its Flatpak sandbox, has registered; none when it has registered two or more (Qt 5 on
  // Wayland registers every window under one placeholder id, so which menu is whose is lost).
  [[nodiscard]] std::optional<std::pair<std::string, std::string>> menuForProcess(std::int32_t pid) const;
  // Runs after a window's menu is registered or removed.
  void setChangedCallback(std::function<void()> callback) { m_changed = std::move(callback); }

private:
  struct Menu {
    std::string path; // the latest registered
    std::uint32_t pid = 0;
    std::string instanceId; // the sender's Flatpak sandbox; empty for the host
    int count = 0; // registrations not yet unregistered
    std::uint64_t order = 0;
  };

  SessionBus& m_bus;
  std::unique_ptr<sdbus::IObject> m_object;
  NameOwnerWatch m_ownerWatch;
  std::map<std::pair<std::uint32_t, std::string>, Menu> m_menus; // (window id, sender)
  std::uint64_t m_registrations = 0;
  std::function<void()> m_changed;
  bool m_serving = false;

  void requestName();
  void notifyChanged() const;
};
