#include "alarm/alarm_wake.h"

#include "core/log.h"
#include "dbus/logind/logind_service.h"
#include "dbus/system_bus.h"
#include "protocols/bus_names.h"

#include <cstdint>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <utility>

namespace {

  constexpr Logger kLog("alarm");

  constexpr auto kInterface = "org.andromeda.System1.Login";

} // namespace

AlarmWake::AlarmWake(SystemBus& bus, LogindService& logind, std::function<void(bool)> able)
    : m_logind(logind), m_able(std::move(able)),
      m_login(
          sdbus::createProxy(
              bus.connection(), sdbus::ServiceName{busname::kSystem1}, sdbus::ObjectPath{"/org/andromeda/System1/Login"}
          )
      ) {
  // System1 forgets the time when it restarts.
  m_owner = NameOwnerWatch::name(
      bus.connection(), busname::kSystem1,
      [this](const std::string& /*name*/, const std::string& /*old*/, const std::string& owner) {
        m_running = !owner.empty();
        if (m_running) {
          send();
        } else {
          m_able(false);
        }
      }
  );
}

AlarmWake::~AlarmWake() = default;

void AlarmWake::follow(std::optional<std::chrono::milliseconds> wake, bool stayAwake) {
  if (std::exchange(m_wake, wake) != wake && m_running) {
    send();
  }
  m_stayAwake = stayAwake;
  holdLid();
}

void AlarmWake::send() {
  const auto at = std::chrono::microseconds(m_wake.value_or(std::chrono::milliseconds::zero()));
  m_login->callMethodAsync("WakeAt")
      .onInterface(kInterface)
      .withArguments(static_cast<std::uint64_t>(at.count()))
      .uponReplyInvoke([this, alive = std::weak_ptr<int>(m_alive)](std::optional<sdbus::Error> error) {
        if (alive.expired()) {
          return;
        }
        if (error.has_value()) {
          kLog.info("alarms do not wake this computer: {}", error->getMessage());
        }
        m_able(!error.has_value());
      });
}

void AlarmWake::holdLid() {
  if (!m_stayAwake) {
    // Free again, logind looks at the lid itself: one that is still closed puts the computer to sleep.
    m_lid = ipc::Fd();
    return;
  }
  if (m_lid || m_asked) {
    return;
  }
  m_asked = true;
  m_logind.inhibit(
      "handle-lid-switch", "Andromeda", "An alarm rings", "block",
      [this, alive = std::weak_ptr<int>(m_alive)](ipc::Fd lid) {
        if (alive.expired()) {
          return;
        }
        m_asked = false;
        // Answered meanwhile: the lock goes with `lid`.
        if (m_stayAwake) {
          m_lid = std::move(lid);
        }
      }
  );
}
