#include "app/session_monitor.h"

#include "core/log.h"
#include "dbus/session_bus.h"
#include "protocols/bus_names.h"

#include <cstdint>

namespace {
  constexpr Logger kLog("session");
  constexpr auto kInhibit = "org.freedesktop.portal.Inhibit";
  constexpr std::uint32_t kRunning = 1;
  constexpr std::uint32_t kQueryEnd = 2;

  void report(const char* call, const std::optional<sdbus::Error>& error) {
    if (error) {
      kLog.warn("{}: {}", call, error->getMessage());
    }
  }
} // namespace

SessionMonitor::SessionMonitor(SessionBus& bus) {
  try {
    m_portal = sdbus::createProxy(
        bus.connection(), sdbus::ServiceName{busname::kPortalFrontend}, sdbus::ObjectPath{"/org/freedesktop/portal/desktop"}
    );
    m_portal->uponSignal("StateChanged")
        .onInterface(kInhibit)
        .call([this](const sdbus::ObjectPath& session, const std::map<std::string, sdbus::Variant>& state) {
          onState(session, state);
        });
    m_portal->callMethodAsync("CreateMonitor")
        .onInterface(kInhibit)
        .withArguments(
            std::string(),
            std::map<std::string, sdbus::Variant>{{"session_handle_token", sdbus::Variant{std::string("andromeda")}}}
        )
        .uponReplyInvoke([](std::optional<sdbus::Error> error, const sdbus::ObjectPath& /*request*/) {
          report("CreateMonitor", error);
        });
  } catch (const sdbus::Error& e) {
    kLog.warn("inhibit portal: {}", e.getMessage());
  }
}

SessionMonitor::~SessionMonitor() = default;

void SessionMonitor::onState(const sdbus::ObjectPath& session, const std::map<std::string, sdbus::Variant>& state) {
  const auto found = state.find("session-state");
  if (found == state.end() || !found->second.containsValueOfType<std::uint32_t>()) {
    return;
  }
  const auto now = found->second.get<std::uint32_t>();
  m_ending = now != kRunning;
  if (now == kQueryEnd) {
    m_portal->callMethodAsync("QueryEndResponse")
        .onInterface(kInhibit)
        .withArguments(session)
        .uponReplyInvoke([](std::optional<sdbus::Error> error) { report("QueryEndResponse", error); });
  }
}
