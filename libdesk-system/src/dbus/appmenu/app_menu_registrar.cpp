#include "dbus/appmenu/app_menu_registrar.h"

#include "core/deferred_call.h"
#include "core/log.h"
#include "dbus/caller.h"
#include "dbus/session_bus.h"

#include <algorithm>
#include <sdbus-c++/sdbus-c++.h>
#include <tuple>
#include <vector>

namespace {

  constexpr Logger kLog("appmenu-registrar");

  const sdbus::ServiceName kBusName{"com.canonical.AppMenu.Registrar"};
  const sdbus::ObjectPath kObjectPath{"/com/canonical/AppMenu/Registrar"};
  constexpr auto kInterface = "com.canonical.AppMenu.Registrar";

} // namespace

AppMenuRegistrar::Lease& AppMenuRegistrar::Lease::operator=(Lease&& other) noexcept {
  if (this != &other) {
    if (m_registrar != nullptr) {
      m_registrar->releaseLease();
    }
    m_registrar = std::exchange(other.m_registrar, nullptr);
  }
  return *this;
}

AppMenuRegistrar::Lease::~Lease() {
  if (m_registrar != nullptr) {
    m_registrar->releaseLease();
  }
}

AppMenuRegistrar::AppMenuRegistrar(SessionBus& bus) : m_bus(bus) {
  m_object = sdbus::createObject(m_bus.connection(), kObjectPath);
  m_object
      ->addVTable(
          sdbus::registerMethod("RegisterWindow")
              .withInputParamNames("windowId", "menuObjectPath")
              .implementedAs([this](std::uint32_t windowId, const sdbus::ObjectPath& path) {
                const std::string sender = m_object->getCurrentlyProcessedMessage().getSender();
                const auto caller = busCaller(m_bus.connection(), sender);
                Menu& menu = m_menus[{windowId, sender}];
                // Qt 5 on Wayland registers each window under one id: which path is whose is lost.
                menu.ambiguous = menu.ambiguous || (menu.count > 0 && menu.path != path);
                ++menu.count;
                menu.path = path;
                menu.pid = caller.has_value() ? caller->pid : 0;
                menu.instanceId = caller.has_value() ? caller->instanceId : std::string{};
                menu.order = ++m_registrations;
                m_object->emitSignal("WindowRegistered")
                    .onInterface(kInterface)
                    .withArguments(windowId, sdbus::BusName{sender}, path);
                notifyChanged();
              }),
          sdbus::registerMethod("UnregisterWindow")
              .withInputParamNames("windowId")
              .implementedAs([this](std::uint32_t windowId) {
                const std::string sender = m_object->getCurrentlyProcessedMessage().getSender();
                const auto it = m_menus.find({windowId, sender});
                if (it != m_menus.end() && --it->second.count <= 0) {
                  m_menus.erase(it);
                  m_object->emitSignal("WindowUnregistered").onInterface(kInterface).withArguments(windowId);
                  notifyChanged();
                }
              }),
          sdbus::registerMethod("GetMenuForWindow")
              .withInputParamNames("windowId")
              .withOutputParamNames("service", "menuObjectPath")
              .implementedAs([this](std::uint32_t windowId) {
                const auto menu = menuForWindow(windowId);
                if (!menu.has_value()) {
                  throw sdbus::Error(sdbus::Error::Name{"com.canonical.AppMenu.Registrar.Error"}, "Window not found");
                }
                return std::tuple{sdbus::BusName{menu->first}, sdbus::ObjectPath{menu->second}};
              }),
          sdbus::registerMethod("GetMenus").withOutputParamNames("menus").implementedAs([this] {
            std::vector<sdbus::Struct<std::uint32_t, sdbus::BusName, sdbus::ObjectPath>> menus;
            for (const auto& [key, menu] : m_menus) {
              menus.emplace_back(key.first, sdbus::BusName{key.second}, sdbus::ObjectPath{menu.path});
            }
            return menus;
          }),
          sdbus::registerSignal("WindowRegistered")
              .withParameters<std::uint32_t, sdbus::BusName, sdbus::ObjectPath>("windowId", "service", "menuObjectPath"),
          sdbus::registerSignal("WindowUnregistered").withParameters<std::uint32_t>("windowId")
      )
      .forInterface(kInterface);
  // A client that exits without UnregisterWindow leaves no menu behind.
  m_ownerWatch = NameOwnerWatch::all(
      m_bus.connection(),
      [this](const std::string& name, const std::string& /*oldOwner*/, const std::string& newOwner) {
        if (name == static_cast<const std::string&>(kBusName) && newOwner.empty()) {
          syncName();
          return;
        }
        if (!newOwner.empty() || !name.starts_with(':')) {
          return;
        }
        const auto removed = std::erase_if(m_menus, [&](const auto& entry) {
          if (entry.first.second != name) {
            return false;
          }
          m_object->emitSignal("WindowUnregistered").onInterface(kInterface).withArguments(entry.first.first);
          return true;
        });
        if (removed != 0) {
          notifyChanged();
        }
      }
  );
}

AppMenuRegistrar::~AppMenuRegistrar() {
  if (!m_serving) {
    return;
  }
  try {
    m_bus.connection().releaseName(kBusName);
  } catch (const sdbus::Error& e) {
    kLog.debug("release {} failed: {}", static_cast<const std::string&>(kBusName), e.what());
  }
}

AppMenuRegistrar::Lease AppMenuRegistrar::serve() {
  ++m_leases;
  syncName();
  return Lease{this};
}

void AppMenuRegistrar::releaseLease() {
  if (--m_leases == 0) {
    DeferredCall::callLaterIfAlive(m_alive, [this] { syncName(); });
  }
}

void AppMenuRegistrar::syncName() {
  const bool wanted = m_leases > 0;
  if (wanted == m_serving) {
    return;
  }
  try {
    if (wanted) {
      m_bus.connection().requestName(kBusName);
      kLog.info("serving {}", static_cast<const std::string&>(kBusName));
    } else {
      m_bus.connection().releaseName(kBusName);
      kLog.info("released {}", static_cast<const std::string&>(kBusName));
    }
    m_serving = wanted;
  } catch (const sdbus::Error& e) {
    kLog.warn(
        "{} {} failed: {}", wanted ? "request" : "release", static_cast<const std::string&>(kBusName), e.what()
    );
  }
}

std::optional<std::pair<std::string, std::string>> AppMenuRegistrar::menuForWindow(std::uint32_t windowId) const {
  // An id another client still holds after its window closed may be reused: the newest registration wins.
  const Menu* newest = nullptr;
  const std::string* sender = nullptr;
  for (auto it = m_menus.lower_bound({windowId, std::string{}}); it != m_menus.end() && it->first.first == windowId;
       ++it) {
    if (newest == nullptr || it->second.order > newest->order) {
      newest = &it->second;
      sender = &it->first.second;
    }
  }
  if (newest == nullptr) {
    return std::nullopt;
  }
  return std::pair{*sender, newest->path};
}

std::optional<std::pair<std::string, std::string>> AppMenuRegistrar::menuForProcess(std::int32_t pid) const {
  if (pid <= 0) {
    return std::nullopt;
  }
  // A Flatpak app reaches the bus through a proxy process: its sandbox instance, not its pid, joins window and menu.
  std::optional<BusCaller> window;
  if (std::ranges::any_of(m_menus, [](const auto& entry) { return !entry.second.instanceId.empty(); })) {
    window = processCaller(static_cast<std::uint32_t>(pid));
  }
  const std::string* instance =
      window.has_value() && window->kind == BusCaller::Kind::Sandboxed && !window->instanceId.empty()
          ? &window->instanceId
          : nullptr;
  std::optional<std::pair<std::string, std::string>> found;
  for (const auto& [key, menu] : m_menus) {
    const bool matches = instance != nullptr ? menu.instanceId == *instance
                                             : menu.instanceId.empty() && menu.pid == static_cast<std::uint32_t>(pid);
    if (!matches) {
      continue;
    }
    if (found.has_value() || menu.ambiguous) {
      return std::nullopt;
    }
    found = std::pair{key.second, menu.path};
  }
  return found;
}

void AppMenuRegistrar::notifyChanged() const {
  if (m_changed) {
    m_changed();
  }
}
