#include "dbus/appmenu/app_menu_registrar.h"

#include "core/log.h"
#include "dbus/session_bus.h"

#include <algorithm>
#include <iterator>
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
                m_menus.insert_or_assign(std::pair{windowId, sender}, path);
                m_object->emitSignal("WindowRegistered")
                    .onInterface(kInterface)
                    .withArguments(windowId, sdbus::BusName{sender}, path);
                notifyChanged();
              }),
          sdbus::registerMethod("UnregisterWindow")
              .withInputParamNames("windowId")
              .implementedAs([this](std::uint32_t windowId) {
                const std::string sender = m_object->getCurrentlyProcessedMessage().getSender();
                if (m_menus.erase({windowId, sender}) != 0) {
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
              menus.emplace_back(key.first, sdbus::BusName{key.second}, sdbus::ObjectPath{menu});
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

std::optional<std::pair<std::string, std::string>> AppMenuRegistrar::menuForWindow(std::uint32_t windowId) const {
  const auto it = m_menus.lower_bound({windowId, {}});
  if (windowId == 0 || it == m_menus.end() || it->first.first != windowId) {
    return std::nullopt;
  }
  const auto next = std::next(it);
  if (next != m_menus.end() && next->first.first == windowId) {
    return std::nullopt;
  }
  return std::pair{it->first.second, it->second};
}

void AppMenuRegistrar::notifyChanged() const {
  if (m_changed) {
    m_changed();
  }
}
