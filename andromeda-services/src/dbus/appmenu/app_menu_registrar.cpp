#include "dbus/appmenu/app_menu_registrar.h"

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
                // Qt registers a replacement menu bar before the old one's deleteLater unregisters the same id.
                const auto it = m_menus.find({windowId, sender});
                if (it != m_menus.end() && --it->second.count == 0) {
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
            const auto caller = busCaller(m_bus.connection(), m_object->getCurrentlyProcessedMessage().getSender());
            for (const auto& [key, menu] : m_menus) {
              if (!caller.has_value() || menu.instanceId != caller->instanceId && !caller->instanceId.empty()) {
                continue; // a sandboxed app sees its own windows only
              }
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
          m_serving = false;
          requestName();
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
  requestName();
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

void AppMenuRegistrar::requestName() {
  try {
    m_bus.connection().requestName(kBusName);
    m_serving = true;
    kLog.info("serving {}", static_cast<const std::string&>(kBusName));
  } catch (const sdbus::Error& e) {
    kLog.warn("request {} failed: {}", static_cast<const std::string&>(kBusName), e.what());
  }
}

std::optional<std::pair<std::string, std::string>> 
AppMenuRegistrar::menuForWindow(std::uint32_t windowId, std::int32_t windowPid) const {
  if (windowId == 0) {
    return std::nullopt;
  }
  // An id another client still holds after its window closed may be reused: the newest registration wins.
  const Menu* newest = nullptr;
  const std::string* sender = nullptr;
  std::optional<std::string> windowInstance; // asked only for a sandboxed app's menu
  const auto fits = [&](const Menu& menu) {
    if (menu.instanceId.empty()) {
      return true;
    }
    if (!windowInstance.has_value()) {
      const auto owner = windowPid > 0 ? processCaller(static_cast<std::uint32_t>(windowPid)) : std::nullopt;
      windowInstance = owner.has_value() ? owner->instanceId : std::string{};
    }
    return menu.instanceId == *windowInstance;
  };
  for (auto it = m_menus.lower_bound({windowId, std::string{}}); it != m_menus.end() && it->first.first == windowId;
       ++it) {
    if ((newest == nullptr || it->second.order > newest->order) && fits(it->second)) {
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
  const Menu* found = nullptr;
  const std::string* sender = nullptr;
  int live = 0;
  for (const auto& [key, menu] : m_menus) {
    const bool matches = instance != nullptr ? menu.instanceId == *instance
                                             : menu.instanceId.empty() && menu.pid == static_cast<std::uint32_t>(pid);
    if (!matches) {
      continue;
    }
    live += menu.count;
    found = &menu;
    sender = &key.second;
  }
  if (live != 1) {
    return std::nullopt;
  }
  return std::pair{*sender, found->path};
}

void AppMenuRegistrar::notifyChanged() const {
  if (m_changed) {
    m_changed();
  }
}
