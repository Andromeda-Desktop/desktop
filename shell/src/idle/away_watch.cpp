#include "idle/away_watch.h"

#include "core/log.h"
#include "dbus/system_bus.h"
#include "protocols/bus_names.h"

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
} // namespace

AwayWatch::AwayWatch(SystemBus& bus, Callback callback, std::chrono::milliseconds firstWait)
    : m_callback(std::move(callback)), m_firstWait(firstWait) {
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
  // A restarted System1 tells only later changes.
  m_owner = NameOwnerWatch::changes(
      bus.connection(), std::string(busname::kSystem1),
      [this](const std::string& /*name*/, const std::string& /*oldOwner*/, const std::string& newOwner) {
        if (!newOwner.empty()) {
          read();
        }
      }
  );
  read();
}

AwayWatch::~AwayWatch() = default;

void AwayWatch::read() {
  m_people->getPropertyAsync("AtScreen")
      .onInterface(kInterface)
      .uponReplyInvoke([this](std::optional<sdbus::Error> error, sdbus::Variant value) {
        if (error) {
          kLog.debug("System1 does not say who is at the screen: {}", error->what());
          set(m_away.value_or(false));
          return;
        }
        apply(value.get<std::uint32_t>());
      });
}

void AwayWatch::apply(std::uint32_t atScreen) {
  const bool away = atScreen != getuid();
  if (away && !m_away.has_value() && m_firstWait > std::chrono::milliseconds::zero()) {
    if (!m_firstAway.active()) {
      m_firstAway.start(m_firstWait, [this] { set(true); });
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
