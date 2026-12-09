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

// Owns com.canonical.AppMenu.Registrar while a lease lives; apps hide their own menu bar while it has an owner.
class AppMenuRegistrar {
public:
  // Keeps the bus name owned while it lives. Move-only; a default one holds nothing.
  class Lease {
  public:
    Lease() = default;
    Lease(Lease&& other) noexcept : m_registrar(std::exchange(other.m_registrar, nullptr)) {}
    Lease& operator=(Lease&& other) noexcept;
    Lease(const Lease&) = delete;
    Lease& operator=(const Lease&) = delete;
    ~Lease();

  private:
    friend class AppMenuRegistrar;
    explicit Lease(AppMenuRegistrar* registrar) : m_registrar(registrar) {}
    AppMenuRegistrar* m_registrar = nullptr;
  };

  explicit AppMenuRegistrar(SessionBus& bus);
  ~AppMenuRegistrar();

  AppMenuRegistrar(const AppMenuRegistrar&) = delete;
  AppMenuRegistrar& operator=(const AppMenuRegistrar&) = delete;

  // The last lease to go releases the name on the next loop turn.
  [[nodiscard]] Lease serve();

  // The (service, menu object path) an X11 window registered.
  [[nodiscard]] std::optional<std::pair<std::string, std::string>> menuForWindow(std::uint32_t windowId) const;
  // The one menu of a process, or of its Flatpak sandbox (Qt 5 on Wayland gives no real window id).
  [[nodiscard]] std::optional<std::pair<std::string, std::string>> menuForProcess(std::int32_t pid) const;
  // Runs after a window's menu is registered or removed.
  void setChangedCallback(std::function<void()> callback) { m_changed = std::move(callback); }

private:
  struct Menu {
    std::string path;
    std::uint32_t pid = 0;
    std::string instanceId; // the sender's Flatpak sandbox; empty for the host
    int count = 0;
    bool ambiguous = false; // registered with more than one path at once
    std::uint64_t order = 0;
  };

  SessionBus& m_bus;
  std::unique_ptr<sdbus::IObject> m_object;
  NameOwnerWatch m_ownerWatch;
  std::map<std::pair<std::uint32_t, std::string>, Menu> m_menus; // (window id, sender)
  std::uint64_t m_registrations = 0;
  std::function<void()> m_changed;
  std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
  int m_leases = 0;
  bool m_serving = false;

  void releaseLease();
  void syncName();
  void notifyChanged() const;
};
