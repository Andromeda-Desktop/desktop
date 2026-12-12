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

  // The (service, menu object path) an X11 window registered.
  [[nodiscard]] std::optional<std::pair<std::string, std::string>> menuForWindow(std::uint32_t windowId) const;
  // Runs after a window's menu is registered or removed.
  void setChangedCallback(std::function<void()> callback) { m_changed = std::move(callback); }

private:
  SessionBus& m_bus;
  std::unique_ptr<sdbus::IObject> m_object;
  NameOwnerWatch m_ownerWatch;
  std::map<std::pair<std::uint32_t, std::string>, std::string> m_menus;
  std::function<void()> m_changed;
  bool m_serving = false;

  void requestName();
  void notifyChanged() const;
};
