#include "dbus/andromeda/people_service.h"

#include "core/log.h"
#include "protocols/bus_names.h"
#include "dbus/system_bus.h"

#include <chrono>
#include <map>
#include <optional>
#include <sdbus-c++/sdbus-c++.h>
#include <unistd.h>
#include <utility>

namespace {
  constexpr Logger kLog("people");
  constexpr auto kInterface = "org.andromeda.System1.People";
  // The service waits up to 5 s for each of two locks and 15 s for the login service.
  constexpr auto kSwitchTimeout = std::chrono::seconds(30);
  using Row = sdbus::Struct<std::uint32_t, std::string, std::string, bool, std::uint64_t>;
} // namespace

PeopleService::PeopleService(SystemBus& bus) {
  m_proxy = sdbus::createProxy(
      bus.connection(), sdbus::ServiceName{busname::kSystem1}, sdbus::ObjectPath{"/org/andromeda/System1/People"}
  );
  // Whoever comes to the screen may have logged somebody in or out meanwhile.
  m_proxy->uponSignal("PropertiesChanged")
      .onInterface("org.freedesktop.DBus.Properties")
      .call([this](const std::string& interface, const std::map<std::string, sdbus::Variant>& changed,
                   const std::vector<std::string>& /*invalidated*/) {
        const auto at = changed.find("AtScreen");
        if (interface != kInterface || at == changed.end()) {
          return;
        }
        refresh();
        if (at->second.get<std::uint32_t>() == 0) {
          takeWanted();
        }
      });
  m_proxy->uponSignal("Rang").onInterface(kInterface).call([this](std::uint32_t uid, const std::string& name, bool alarm) {
    if (!m_rangCallback || uid == getuid()) {
      return;
    }
    if (!m_wantedCallback) {
      m_rangCallback(uid, name, alarm);
      return;
    }
    // A login screen stays open behind the sessions it opened: it rings only in front.
    m_proxy->getPropertyAsync("AtScreen")
        .onInterface(kInterface)
        .uponReplyInvoke([this, uid, name, alarm](std::optional<sdbus::Error> error, sdbus::Variant at) {
          if (!error && at.get<std::uint32_t>() == 0) {
            m_rangCallback(uid, name, alarm);
          }
        });
  });
  refresh();
}

void PeopleService::ring(bool alarm) {
  m_proxy->callMethodAsync("Ring").onInterface(kInterface).withArguments(alarm).uponReplyInvoke(
      [](std::optional<sdbus::Error> error) {
        if (error) {
          kLog.warn("Ring: {}", error->what());
        }
      }
  );
}

PeopleService::~PeopleService() = default;

void PeopleService::setWantedCallback(std::function<void(const std::string&)> callback) {
  m_wantedCallback = std::move(callback);
  takeWanted();
}

void PeopleService::takeWanted() {
  if (!m_wantedCallback) {
    return;
  }
  m_proxy->callMethodAsync("TakeWanted")
      .onInterface(kInterface)
      .uponReplyInvoke([this](std::optional<sdbus::Error> error, const std::string& login) {
        if (error) {
          kLog.debug("TakeWanted: {}", error->what());
          return;
        }
        m_wantedCallback(login);
      });
}

void PeopleService::refresh() {
  m_proxy->callMethodAsync("CanSwitch")
      .onInterface(kInterface)
      .uponReplyInvoke([this](std::optional<sdbus::Error> error, bool can) {
        if (error || !can) {
          set({});
          return;
        }
        m_proxy->callMethodAsync("List").onInterface(kInterface).uponReplyInvoke(
            [this](std::optional<sdbus::Error> listError, const std::vector<Row>& rows) {
              if (listError) {
                kLog.warn("People.List: {}", listError->what());
                return;
              }
              std::vector<Person> others;
              others.reserve(rows.size());
              for (const Row& row : rows) {
                others.push_back({
                    .uid = row.get<0>(),
                    .login = row.get<1>(),
                    .name = row.get<2>(),
                    .loggedIn = row.get<3>(),
                });
              }
              set(std::move(others));
            }
        );
      });
}

void PeopleService::set(std::vector<Person> others) {
  if (others == m_others) {
    return;
  }
  m_others = std::move(others);
  if (m_changeCallback) {
    m_changeCallback();
  }
}

void PeopleService::switchTo(
    const std::string& login, std::function<void(const std::string&)> failed, std::function<void()> loginNeeded
) {
  if (m_switching) {
    return;
  }
  m_switching = true;
  m_proxy->callMethodAsync("Switch")
      .onInterface(kInterface)
      .withTimeout(kSwitchTimeout)
      .withArguments(login)
      .uponReplyInvoke([this, login, failed = std::move(failed), loginNeeded = std::move(loginNeeded)](
                           std::optional<sdbus::Error> error, const std::string& to
                       ) {
        m_switching = false;
        if (error) {
          kLog.warn("switch to {}: {}", login, error->what());
          if (failed) {
            failed(error->getMessage());
          }
        } else if (to == "login" && loginNeeded) {
          loginNeeded();
        }
      });
}
