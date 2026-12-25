#include "capture/portal_cast.h"

#include "core/deferred_call.h"
#include "core/log.h"
#include "dbus/session_bus.h"
#include "protocols/bus_names.h"

#include <algorithm>
#include <format>
#include <optional>
#include <utility>
#include <vector>

namespace {

  constexpr Logger kLog("portal-cast");

  const sdbus::ServiceName kPortalBusName{busname::kPortalFrontend};
  const sdbus::ObjectPath kPortalPath{"/org/freedesktop/portal/desktop"};
  constexpr auto kScreenCast = "org.freedesktop.portal.ScreenCast";
  constexpr auto kRequest = "org.freedesktop.portal.Request";
  constexpr auto kSession = "org.freedesktop.portal.Session";
  constexpr std::uint32_t kSourceMonitor = 1;
  constexpr std::uint32_t kCursorHidden = 1;
  constexpr std::uint32_t kCursorEmbedded = 2;
  constexpr std::uint32_t kPersistWhileRunning = 1;
  constexpr std::uint32_t kResponseCancelled = 1;

  std::string nextToken() {
    static std::uint64_t count = 0;
    return std::format("andromeda_rec{}", ++count);
  }

} // namespace

PortalCast::PortalCast(SessionBus& bus, std::string& restoreToken) : m_bus(bus), m_restoreToken(restoreToken) {}

PortalCast::~PortalCast() {
  if (m_session.empty()) {
    return;
  }
  try {
    sdbus::createProxy(m_bus.connection(), kPortalBusName, sdbus::ObjectPath{m_session})
        ->callMethod("Close")
        .onInterface(kSession)
        .dontExpectReply();
  } catch (const sdbus::Error& e) {
    kLog.debug("closing the portal session failed: {}", e.what());
  }
}

void PortalCast::open(bool pointer, Done done) {
  m_pointer = pointer;
  m_done = std::move(done);
  try {
    m_ownerWatch = NameOwnerWatch::changes(
        m_bus.connection(), kPortalBusName,
        [this](const std::string& /*name*/, const std::string& /*oldOwner*/, const std::string& newOwner) {
          // A gained owner is D-Bus activation; a lost owner forgets the session, so no Response comes.
          if (newOwner.empty()) {
            fail("the portal stopped");
          }
        }
    );
    m_portal = sdbus::createProxy(m_bus.connection(), kPortalBusName, kPortalPath);
    request(
        "CreateSession",
        [this](const Results& results) {
          const auto handle = results.find("session_handle");
          if (handle == results.end()) {
            fail("the portal gave no session");
            return;
          }
          m_session = handle->second.get<std::string>();
          selectSources();
        },
        [this](sdbus::IProxy& portal, Results options) {
          options["session_handle_token"] = sdbus::Variant{nextToken()};
          portal.callMethodAsync("CreateSession")
              .onInterface(kScreenCast)
              .withArguments(options)
              .uponReplyInvoke(failOnError());
        }
    );
  } catch (const sdbus::Error& e) {
    fail(e.what());
  }
}

std::function<void(std::optional<sdbus::Error>, sdbus::ObjectPath)> PortalCast::failOnError() {
  return [this, alive = std::weak_ptr(m_alive)](std::optional<sdbus::Error> error, const sdbus::ObjectPath&) {
    if (error.has_value() && !alive.expired()) {
      fail(error->what());
    }
  };
}

void PortalCast::fail(std::string reason) {
  DeferredCall::callLaterIfAlive(m_alive, [this, reason = std::move(reason)]() {
    if (const Done done = std::exchange(m_done, nullptr)) {
      done(std::unexpected(reason));
    }
  });
}

void PortalCast::request(
    const std::string& method, std::function<void(const Results&)> onResponse,
    std::function<void(sdbus::IProxy&, Results)> call
) {
  const std::string token = nextToken();
  std::string sender = m_bus.connection().getUniqueName().substr(1);
  std::ranges::replace(sender, '.', '_');
  // Subscribed before the call, so a fast Response is never missed.
  m_request = sdbus::createProxy(
      m_bus.connection(), kPortalBusName,
      sdbus::ObjectPath{std::format("/org/freedesktop/portal/desktop/request/{}/{}", sender, token)}
  );
  m_request->uponSignal("Response")
      .onInterface(kRequest)
      .call([this, onResponse = std::move(onResponse), method](std::uint32_t response, const Results& results) {
        kLog.debug("{} answered {}", method, response);
        // The request proxy is running this handler; the next step replaces it.
        DeferredCall::callLaterIfAlive(m_alive, [this, onResponse, method, response, results]() {
          if (m_done == nullptr) {
            return;
          }
          if (response != 0) {
            fail(response == kResponseCancelled ? std::string{} : std::format("the portal refused {}", method));
            return;
          }
          try {
            onResponse(results);
          } catch (const sdbus::Error& e) {
            fail(e.what());
          }
        });
      });
  call(*m_portal, Results{{"handle_token", sdbus::Variant{token}}});
}

void PortalCast::selectSources() {
  request(
      "SelectSources", [this](const Results& /*results*/) { start(); },
      [this](sdbus::IProxy& portal, Results options) {
        options["types"] = sdbus::Variant{kSourceMonitor};
        options["cursor_mode"] = sdbus::Variant{m_pointer ? kCursorEmbedded : kCursorHidden};
        options["persist_mode"] = sdbus::Variant{kPersistWhileRunning};
        if (!m_restoreToken.empty()) {
          options["restore_token"] = sdbus::Variant{m_restoreToken};
        }
        portal.callMethodAsync("SelectSources")
            .onInterface(kScreenCast)
            .withArguments(sdbus::ObjectPath{m_session}, options)
            .uponReplyInvoke(failOnError());
      }
  );
}

void PortalCast::start() {
  request(
      "Start",
      [this](const Results& results) {
        if (const auto token = results.find("restore_token"); token != results.end()) {
          m_restoreToken = token->second.get<std::string>();
        }
        const auto streams = results.find("streams");
        const auto list = streams != results.end()
            ? streams->second.get<std::vector<sdbus::Struct<std::uint32_t, Results>>>()
            : std::vector<sdbus::Struct<std::uint32_t, Results>>{};
        if (list.empty()) {
          fail("the portal returned no stream");
          return;
        }
        const Results& properties = std::get<1>(list.front());
        const auto pair = [&](const char* name) {
          const auto found = properties.find(name);
          return found != properties.end() ? found->second.get<sdbus::Struct<std::int32_t, std::int32_t>>()
                                           : sdbus::Struct<std::int32_t, std::int32_t>{0, 0};
        };
        const auto [x, y] = pair("position");
        const auto [width, height] = pair("size");
        openRemote(std::get<0>(list.front()), {.x = x, .y = y, .width = width, .height = height});
      },
      [this](sdbus::IProxy& portal, Results options) {
        portal.callMethodAsync("Start")
            .onInterface(kScreenCast)
            .withArguments(sdbus::ObjectPath{m_session}, std::string{}, options)
            .uponReplyInvoke(failOnError());
      }
  );
}

void PortalCast::openRemote(std::uint32_t node, LogicalRect screen) {
  m_portal->callMethodAsync("OpenPipeWireRemote")
      .onInterface(kScreenCast)
      .withArguments(sdbus::ObjectPath{m_session}, Results{})
      .uponReplyInvoke([this, alive = std::weak_ptr(m_alive), node,
                        screen](std::optional<sdbus::Error> error, sdbus::UnixFd fd) {
        if (alive.expired()) {
          return;
        }
        if (error.has_value()) {
          fail(error->what());
          return;
        }
        DeferredCall::callLaterIfAlive(
            m_alive, [this, node, screen, remote = std::make_shared<sdbus::UnixFd>(std::move(fd))]() {
              // The stream says itself when the portal goes from now on.
              m_ownerWatch = {};
              if (const Done done = std::exchange(m_done, nullptr)) {
                done(Stream{.fd = remote->get(), .node = node, .screen = screen});
              }
            }
        );
      });
}
