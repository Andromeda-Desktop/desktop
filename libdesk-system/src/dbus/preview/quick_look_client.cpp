#include "dbus/preview/quick_look_client.h"

#include "core/log.h"
#include "dbus/name_owner_watch.h"
#include "dbus/session_bus.h"

#include <sdbus-c++/sdbus-c++.h>

namespace {
  constexpr Logger kLog("quick-look");
  constexpr const char* kService = "org.gnome.NautilusPreviewer";
  const sdbus::InterfaceName kInterface{"org.gnome.NautilusPreviewer2"};
} // namespace

QuickLookClient::QuickLookClient(SessionBus& bus) : m_bus(bus) {}

QuickLookClient::~QuickLookClient() = default;

sdbus::IProxy* QuickLookClient::proxy() {
  if (m_proxy) {
    return m_proxy.get();
  }
  try {
    // A proxy reaches any name; a call to a name nobody owns or can start fails only in its reply.
    if (!nameReachable(m_bus.connection(), kService)) {
      kLog.warn("Quick Look unavailable: {} is not installed", kService);
      return nullptr;
    }
    m_proxy = sdbus::createProxy(
        m_bus.connection(), sdbus::ServiceName{kService}, sdbus::ObjectPath{"/org/gnome/NautilusPreviewer"}
    );
    m_proxy->uponSignal("Closed").onInterface(sdbus::InterfaceName{"dev.andromeda.Preview1"}).call([this] {
      if (m_onClosed) {
        m_onClosed();
      }
    });
    m_proxy->uponSignal("SelectionEvent").onInterface(kInterface).call([this](std::int32_t direction) {
      if (const auto step = selectionStep(direction); step != 0 && m_onSelection) {
        m_onSelection(step);
      }
    });
  } catch (const sdbus::Error& e) {
    kLog.warn("Quick Look unavailable: {}", e.what());
    m_proxy.reset();
  }
  return m_proxy.get();
}

bool QuickLookClient::show(const std::string& uri, const std::string& parentHandle, bool toggle) {
  return show(uri, parentHandle, toggle, 0, 0);
}

bool QuickLookClient::show(const std::string& uri, const std::string& parentHandle, bool toggle,
                           std::uint32_t index, std::uint32_t total) {
  const auto request = ++m_request;
  sdbus::IProxy* previewer = proxy();
  if (previewer == nullptr) {
    return false;
  }
  try {
    if (index > 0 && index <= total) {
      previewer->callMethodAsync("ShowFileAt")
          .onInterface(sdbus::InterfaceName{"dev.andromeda.Preview1"})
          .withArguments(uri, parentHandle, toggle, index, total)
          .uponReplyInvoke([this, request, uri, parentHandle, toggle](std::optional<sdbus::Error> error) {
            if (!error || request != m_request) {
              return;
            }
            if (error->getName() == "org.freedesktop.DBus.Error.UnknownMethod" ||
                error->getName() == "org.freedesktop.DBus.Error.UnknownInterface") {
              show(uri, parentHandle, toggle);
            } else {
              kLog.warn("Quick Look for {} failed: {}", uri, error->what());
            }
          });
      return true;
    }
    previewer->callMethodAsync("ShowFile")
        .onInterface(kInterface)
        .withArguments(uri, parentHandle, toggle)
        .uponReplyInvoke([uri](std::optional<sdbus::Error> error) {
          if (error.has_value()) {
            kLog.warn("Quick Look for {} failed: {}", uri, error->what());
          }
        });
  } catch (const sdbus::Error& e) {
    kLog.warn("Quick Look for {} not sent: {}", uri, e.what());
    return false;
  }
  return true;
}

void QuickLookClient::close() {
  ++m_request;
  sdbus::IProxy* previewer = proxy();
  if (previewer == nullptr) {
    return;
  }
  try {
    previewer->callMethodAsync("Close").onInterface(kInterface).uponReplyInvoke([](std::optional<sdbus::Error> error) {
      if (error.has_value()) {
        kLog.debug("Quick Look close failed: {}", error->what());
      }
    });
  } catch (const sdbus::Error& e) {
    kLog.debug("Quick Look close not sent: {}", e.what());
  }
}

void QuickLookClient::setOnSelection(std::function<void(std::int32_t direction)> onSelection) {
  m_onSelection = std::move(onSelection);
}
