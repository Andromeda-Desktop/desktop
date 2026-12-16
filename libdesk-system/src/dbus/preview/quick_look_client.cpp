#include "dbus/preview/quick_look_client.h"

#include "core/log.h"
#include "dbus/name_owner_watch.h"
#include "dbus/session_bus.h"

#include <atomic>
#include <sdbus-c++/sdbus-c++.h>

namespace {
  constexpr Logger kLog("quick-look");
  constexpr const char* kService = "org.gnome.NautilusPreviewer";
  const sdbus::InterfaceName kInterface{"org.gnome.NautilusPreviewer2"};
  const sdbus::InterfaceName kPreview{"dev.andromeda.Preview1"};
  std::atomic<std::uint64_t> nextRequester{1};

  bool unsupported(const sdbus::Error& error) {
    return error.getName() == "org.freedesktop.DBus.Error.UnknownMethod"
        || error.getName() == "org.freedesktop.DBus.Error.UnknownInterface";
  }
} // namespace

QuickLookClient::QuickLookClient(SessionBus& bus)
    : m_requester(nextRequester.fetch_add(1, std::memory_order_relaxed)), m_bus(bus) {}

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
    m_proxy->uponSignal("ClosedFor").onInterface(kPreview).call([this](std::uint64_t requester, std::uint64_t serial) {
      if (requester == m_requester) {
        finish(serial);
      }
    });
    m_proxy->uponSignal("SelectionEventFor").onInterface(kPreview).call(
        [this](std::uint64_t requester, std::uint64_t serial, std::int32_t direction) {
          if (requester != m_requester || serial == 0 || serial != m_activeRequest) {
            return;
          }
          if (const auto step = selectionStep(direction); step != 0 && m_onSelection) {
            m_onSelection(step);
          }
        }
    );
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
  sdbus::IProxy* previewer = proxy();
  if (previewer == nullptr) {
    return false;
  }
  const auto request = ++m_serial;
  m_activeRequest = request;
  try {
    previewer->callMethodAsync("ShowFileFor")
        .onInterface(kPreview)
        .withArguments(uri, parentHandle, toggle, index, total, m_requester, request)
        .uponReplyInvoke([this, request, uri, parentHandle, index, total](std::optional<sdbus::Error> error) {
          if (!error || request != m_activeRequest) {
            return;
          }
          if (unsupported(*error)) {
            showLegacy(uri, parentHandle, index, total, request);
          } else {
            kLog.warn("Quick Look for {} failed: {}", uri, error->what());
            finish(request);
          }
        });
  } catch (const sdbus::Error& e) {
    kLog.warn("Quick Look for {} not sent: {}", uri, e.what());
    finish(request);
    return false;
  }
  return true;
}

void QuickLookClient::showLegacy(const std::string& uri, const std::string& parentHandle,
                                 std::uint32_t index, std::uint32_t total, std::uint64_t request) {
  // Sushi and previous Andromeda builds have no ownership metadata. Retain basic opening and positioning, but
  // never toggle or close their shared window on another request's behalf or trust their broadcast events.
  try {
    if (index > 0 && index <= total) {
      m_proxy->callMethodAsync("ShowFileAt")
          .onInterface(kPreview)
          .withArguments(uri, parentHandle, false, index, total)
          .uponReplyInvoke([this, request, uri, parentHandle](std::optional<sdbus::Error> error) {
            if (!error || request != m_activeRequest) {
              return;
            }
            if (unsupported(*error)) {
              showLegacy(uri, parentHandle, 0, 0, request);
            } else {
              kLog.warn("Quick Look for {} failed: {}", uri, error->what());
              finish(request);
            }
          });
      return;
    }
    m_proxy->callMethodAsync("ShowFile")
        .onInterface(kInterface)
        .withArguments(uri, parentHandle, false)
        .uponReplyInvoke([this, request, uri](std::optional<sdbus::Error> error) {
          if (error && request == m_activeRequest) {
            kLog.warn("Quick Look for {} failed: {}", uri, error->what());
            finish(request);
          }
        });
  } catch (const sdbus::Error& e) {
    kLog.warn("Quick Look for {} not sent: {}", uri, e.what());
    finish(request);
  }
}

void QuickLookClient::close() {
  if (m_activeRequest == 0) {
    return;
  }
  const auto request = std::exchange(m_activeRequest, 0);
  // Invalidate pending replies before sending, so a delayed UnknownMethod cannot reopen after Close.
  try {
    m_proxy->callMethodAsync("CloseFor")
        .onInterface(kPreview)
        .withArguments(m_requester, request)
        .uponReplyInvoke([](std::optional<sdbus::Error> error) {
          if (error && !unsupported(*error)) {
            kLog.debug("Quick Look close failed: {}", error->what());
          }
        });
  } catch (const sdbus::Error& e) {
    kLog.debug("Quick Look close not sent: {}", e.what());
  }
}

void QuickLookClient::finish(std::uint64_t request) {
  if (request != 0 && request == m_activeRequest) {
    m_activeRequest = 0;
    if (m_onClosed) {
      m_onClosed();
    }
  }
}

void QuickLookClient::setOnSelection(std::function<void(std::int32_t direction)> onSelection) {
  m_onSelection = std::move(onSelection);
}
