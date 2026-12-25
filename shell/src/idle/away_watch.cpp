#include "idle/away_watch.h"

#include "core/log.h"
#include "protocols/bus_names.h"
#include "dbus/system_bus.h"

#include <chrono>
#include <exception>
#include <map>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {
  constexpr Logger kLog("away");
  constexpr auto kInterface = "org.andromeda.System1.People";
  // A login starts the shell while the login screen is still in front, for about a second.
  constexpr auto kLoginWait = std::chrono::seconds(10);
} // namespace

AwayWatch::AwayWatch(SystemBus& bus, Callback callback) : m_callback(std::move(callback)) {
  m_people = sdbus::createProxy(
      bus.connection(), sdbus::ServiceName{busname::kSystem1}, sdbus::ObjectPath{"/org/andromeda/System1/People"}
  );
  m_people->uponSignal("PropertiesChanged")
      .onInterface("org.freedesktop.DBus.Properties")
      .call([this](const std::string& interface, const std::map<std::string, sdbus::Variant>& changed,
                   const std::vector<std::string>& /*invalidated*/) {
        if (const auto at = changed.find("AtScreen"); interface == kInterface && at != changed.end()) {
          apply(at->second.get<std::uint32_t>());
        }
      });
  m_people->getPropertyAsync("AtScreen")
      .onInterface(kInterface)
      .uponReplyInvoke([this](std::optional<sdbus::Error> error, sdbus::Variant value) {
        if (error) {
          kLog.debug("System1 does not say who is at the screen: {}", error->what());
          set(false);
          return;
        }
        apply(value.get<std::uint32_t>());
      });
}

AwayWatch::~AwayWatch() = default;

void AwayWatch::apply(std::uint32_t atScreen) {
  const bool away = atScreen != getuid();
  if (away && !m_away.has_value()) {
    if (!m_firstAway.active()) {
      m_firstAway.start(kLoginWait, [this] { set(true); });
    }
    return;
  }
  m_firstAway.stop();
  set(away);
}

void AwayWatch::set(bool away) {
  if (m_away == away) {
    return;
  }
  m_away = away;
  kLog.info("{} at the screen", away ? "somebody else is" : "this user is");
  m_callback(away);
}
