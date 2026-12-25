#include "capture/portal_cast.h"

#include "core/deferred_call.h"
#include "core/log.h"
#include "dbus/session_bus.h"
#include "i18n/i18n.h"

#include <format>
#include <optional>
#include <utility>
#include <vector>

namespace {

  constexpr Logger kLog("portal-cast");

  // Our portal itself. The frontend would open the picker, and it cannot name a source.
  const sdbus::ServiceName kPortalBusName{"org.freedesktop.impl.portal.desktop.andromeda"};
  const sdbus::ObjectPath kPortalPath{"/org/freedesktop/portal/desktop"};
  constexpr auto kScreenCast = "org.freedesktop.impl.portal.ScreenCast";
  constexpr auto kSession = "org.freedesktop.impl.portal.Session";
  constexpr std::uint32_t kSourceMonitor = 1;
  constexpr std::uint32_t kSourceWindow = 2;
  constexpr std::uint32_t kCursorHidden = 1;
  constexpr std::uint32_t kCursorEmbedded = 2;
  // The version of the portal's restore data that names a window by its identifier.
  constexpr std::uint32_t kRestoreDataVersion = 2;

  std::string nextPath(const char* kind) {
    static std::uint64_t count = 0;
    return std::format("/org/freedesktop/portal/desktop/{}/andromeda_shell/cast{}", kind, ++count);
  }

  sdbus::Struct<std::int32_t, std::int32_t>
  pairOf(const std::map<std::string, sdbus::Variant>& properties, const char* name) {
    const auto found = properties.find(name);
    return found != properties.end() ? found->second.get<sdbus::Struct<std::int32_t, std::int32_t>>()
                                     : sdbus::Struct<std::int32_t, std::int32_t>{0, 0};
  }

} // namespace

PortalCast::PortalCast(SessionBus& bus) : m_bus(bus) {}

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

void PortalCast::open(const capture_session::ScreenTarget& screen, bool pointer, Done done) {
  open(
      kSourceMonitor, {{"kind", sdbus::Variant{std::string{"monitor"}}}, {"output", sdbus::Variant{screen.output}}},
      pointer, std::move(done)
  );
}

void PortalCast::open(const capture_session::WindowTarget& window, bool pointer, Done done) {
  open(
      kSourceWindow,
      {{"kind", sdbus::Variant{std::string{"window"}}}, {"identifier", sdbus::Variant{window.identifier}}}, pointer,
      std::move(done)
  );
}

void PortalCast::open(std::uint32_t type, Results source, bool pointer, Done done) {
  m_done = std::move(done);
  try {
    m_portal = sdbus::createProxy(m_bus.connection(), kPortalBusName, kPortalPath);
  } catch (const sdbus::Error& e) {
    finish(std::unexpected(e.what()));
    return;
  }
  // Closed also when CreateSession has not answered yet: calls from one sender arrive in order.
  m_session = nextPath("session");
  const sdbus::ObjectPath session{m_session};

  const auto start = [this, session](const Results& /*selected*/) {
    call(
        "Start",
        [this](const Results& results) {
          const auto streams = results.find("streams");
          const auto list = streams != results.end()
              ? streams->second.get<std::vector<sdbus::Struct<std::uint32_t, Results>>>()
              : std::vector<sdbus::Struct<std::uint32_t, Results>>{};
          if (list.empty()) {
            finish(std::unexpected("the portal returned no stream"));
            return;
          }
          const auto& [node, properties] = list.front();
          const auto [x, y] = pairOf(properties, "position");
          const auto [width, height] = pairOf(properties, "size");
          finish(Stream{.node = node, .screen = {.x = x, .y = y, .width = width, .height = height}});
        },
        session, std::string{}, std::string{}, Results{}
    );
  };
  const Results options{
      {"types", sdbus::Variant{type}},
      {"cursor_mode", sdbus::Variant{pointer ? kCursorEmbedded : kCursorHidden}},
      {"restore_data",
       sdbus::Variant{sdbus::Struct<std::string, std::uint32_t, sdbus::Variant>{
           "andromeda", kRestoreDataVersion, sdbus::Variant{std::vector<Results>{std::move(source)}}
       }}},
  };
  call(
      "CreateSession",
      [this, session, options, start](const Results& /*created*/) {
        call("SelectSources", start, session, std::string{}, options);
      },
      session, std::string{}, Results{}
  );
}

template <typename... Args>
void PortalCast::call(const char* method, std::function<void(const Results&)> next, Args&&... args) {
  m_portal->callMethodAsync(method)
      .onInterface(kScreenCast)
      .withArguments(sdbus::ObjectPath{nextPath("request")}, std::forward<Args>(args)...)
      .uponReplyInvoke([this, alive = std::weak_ptr(m_alive), method, next = std::move(next)](
                           std::optional<sdbus::Error> error, std::uint32_t response, const Results& results
                       ) {
        if (alive.expired()) {
          return;
        }
        if (error.has_value()) {
          finish(std::unexpected(error->what()));
          return;
        }
        kLog.debug("{} answered {}", method, response);
        if (response != 0) {
          finish(std::unexpected(i18n::tr("recording.source-gone")));
          return;
        }
        try {
          next(results);
        } catch (const sdbus::Error& e) {
          finish(std::unexpected(e.what()));
        }
      });
}

void PortalCast::finish(std::expected<Stream, std::string> result) {
  DeferredCall::callLaterIfAlive(m_alive, [this, result = std::move(result)]() {
    if (const Done done = std::exchange(m_done, nullptr)) {
      done(result);
    }
  });
}
