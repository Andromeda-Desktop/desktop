#include "dbus/preview/quick_look_client.h"

#include "core/log.h"
#include "dbus/session_bus.h"

#include <sdbus-c++/sdbus-c++.h>

namespace {
  constexpr Logger kLog("quick-look");
  const sdbus::InterfaceName kInterface{"org.gnome.NautilusPreviewer2"};
} // namespace

QuickLookClient::QuickLookClient(SessionBus& bus) : m_bus(bus) {}

QuickLookClient::~QuickLookClient() = default;

sdbus::IProxy* QuickLookClient::proxy() {
  if (m_proxy) {
    return m_proxy.get();
  }
  try {
    m_proxy = sdbus::createProxy(
        m_bus.connection(), sdbus::ServiceName{"org.gnome.NautilusPreviewer"},
        sdbus::ObjectPath{"/org/gnome/NautilusPreviewer"}
    );
    m_proxy->uponSignal("SelectionEvent").onInterface(kInterface).call([this](std::int32_t direction) {
      if (m_onSelection) {
        m_onSelection(direction);
      }
    });
  } catch (const sdbus::Error& e) {
    kLog.warn("Quick Look unavailable: {}", e.what());
    m_proxy.reset();
  }
  return m_proxy.get();
}

bool QuickLookClient::show(const std::string& uri, const std::string& parentHandle, bool toggle) {
  sdbus::IProxy* previewer = proxy();
  if (previewer == nullptr) {
    return false;
  }
  previewer->callMethodAsync("ShowFile")
      .onInterface(kInterface)
      .withArguments(uri, parentHandle, toggle)
      .uponReplyInvoke([uri](std::optional<sdbus::Error> error) {
        if (error.has_value()) {
          kLog.warn("Quick Look for {} failed: {}", uri, error->what());
        }
      });
  return true;
}

void QuickLookClient::close() {
  sdbus::IProxy* previewer = proxy();
  if (previewer == nullptr) {
    return;
  }
  previewer->callMethodAsync("Close").onInterface(kInterface).uponReplyInvoke([](std::optional<sdbus::Error> error) {
    if (error.has_value()) {
      kLog.debug("Quick Look close failed: {}", error->what());
    }
  });
}

void QuickLookClient::setOnSelection(std::function<void(std::int32_t direction)> onSelection) {
  m_onSelection = std::move(onSelection);
}
