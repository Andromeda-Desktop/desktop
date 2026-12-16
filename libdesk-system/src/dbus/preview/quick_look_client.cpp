#include "dbus/preview/quick_look_client.h"

#include "core/log.h"
#include "dbus/name_owner_watch.h"
#include "dbus/session_bus.h"

#include <atomic>
#include <sdbus-c++/sdbus-c++.h>

namespace {
  constexpr Logger kLog("quick-look");
  constexpr const char* kService = "org.gnome.NautilusPreviewer";
  const sdbus::ObjectPath kPath{"/org/gnome/NautilusPreviewer"};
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

QuickLookClient::~QuickLookClient() {
  close();
}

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
    m_proxy = sdbus::createProxy(m_bus.connection(), sdbus::ServiceName{kService}, kPath);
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
            m_onSelection(step, serial);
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
                           std::uint32_t index, std::uint32_t total, std::uint64_t previous) {
  if (previous != 0 && previous != m_activeRequest) {
    return false;
  }
  sdbus::IProxy* previewer = proxy();
  if (previewer == nullptr) {
    return false;
  }
  const auto request = ++m_serial;
  m_activeRequest = request;
  try {
    auto call = previewer->createMethodCall(kPreview, sdbus::MethodName{"ShowFileFor"});
    call << uri << parentHandle << toggle << index << total << m_requester << request << previous;
    previewer->callMethodAsync(call, [this, request, uri, parentHandle, index, total, previous](
                                         sdbus::MethodReply reply, std::optional<sdbus::Error> error) {
      if (!error || request != m_activeRequest) {
        return;
      }
      if (const char* owner = reply.getSender(); previous == 0 && unsupported(*error) && owner != nullptr && owner[0] == ':') {
        // The well-known name can change owners while the error is in flight. Do not replay the old open there.
        showLegacy(uri, parentHandle, index, total, request, owner);
      } else {
        if (error->getName() != "dev.andromeda.Preview1.StaleRequest") {
          kLog.warn("Quick Look for {} failed: {}", uri, error->what());
        }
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
                                 std::uint32_t index, std::uint32_t total, std::uint64_t request,
                                 const std::string& owner) {
  // Sushi and previous Andromeda builds have no ownership metadata. Retain basic opening and positioning, but
  // never toggle or close their shared window on another request's behalf or trust their broadcast events.
  try {
    // The destination proxy only constructs the message. The persistent proxy tracks/cancels its reply callback.
    auto destination = sdbus::createProxy(m_bus.connection(), sdbus::ServiceName{owner}, kPath);
    if (index > 0 && index <= total) {
      auto call = destination->createMethodCall(kPreview, sdbus::MethodName{"ShowFileAt"});
      call << uri << parentHandle << false << index << total;
      m_proxy->callMethodAsync(call, [this, request, uri, parentHandle, owner](
                                         sdbus::MethodReply reply, std::optional<sdbus::Error> error) {
        if (!error || request != m_activeRequest) {
          return;
        }
        const char* from = reply.getSender();
        if (unsupported(*error) && from != nullptr && owner == from) {
          showLegacy(uri, parentHandle, 0, 0, request, owner);
        } else {
          kLog.warn("Quick Look for {} failed: {}", uri, error->what());
          finish(request);
        }
      });
      return;
    }
    auto call = destination->createMethodCall(kInterface, sdbus::MethodName{"ShowFile"});
    call << uri << parentHandle << false;
    m_proxy->callMethodAsync(call, [this, request, uri](sdbus::MethodReply, std::optional<sdbus::Error> error) {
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

void QuickLookClient::setOnSelection(std::function<void(std::int32_t direction, std::uint64_t serial)> onSelection) {
  m_onSelection = std::move(onSelection);
}
