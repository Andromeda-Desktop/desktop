#include "dbus/andromeda/lock_notice_client.h"

#include "core/log.h"
#include "dbus/session_bus.h"
#include "lock_notice/lock_alarm_wire.h"
#include "lock_notice/lock_call_wire.h"
#include "lock_notice/lock_notice_wire.h"
#include "lock_notice/lock_timer_wire.h"

#include <algorithm>
#include <array>
#include <map>
#include <sdbus-c++/IConnection.h>
#include <sdbus-c++/IProxy.h>
#include <sdbus-c++/Message.h>

namespace {

  constexpr Logger kLog("lock");

  const sdbus::ServiceName kShellBusName{"org.andromeda.Shell1"};
  const sdbus::ObjectPath kShellPath{"/org/andromeda/Shell1"};
  constexpr auto kShellInterface = "org.andromeda.Shell1";
  constexpr auto kPropertiesInterface = "org.freedesktop.DBus.Properties";
  constexpr std::array kProperties{lock_notice_wire::kProperty, lock_timer_wire::kProperty, lock_alarm_wire::kProperty,
                                   lock_call_wire::kProperty};

} // namespace

LockNoticeClient::LockNoticeClient(SessionBus& bus) {
  m_ownerMatch = NameOwnerWatch::changes(
      bus.connection(), kShellBusName,
      [this](const std::string& /*name*/, const std::string& /*oldOwner*/, const std::string& newOwner) {
        store({});
        storeTimers({});
        storeAlarms({});
        storeCalls({});
        if (!newOwner.empty()) {
          refresh();
        }
      }
  );

  m_shell = sdbus::createProxy(bus.connection(), kShellBusName, kShellPath);
  m_shell->uponSignal("PropertiesChanged")
      .onInterface(kPropertiesInterface)
      .call([this](
                const std::string& interfaceName, const std::map<std::string, sdbus::Variant>& changed,
                const std::vector<std::string>& invalidated
            ) {
        if (interfaceName != kShellInterface) {
          return;
        }
        for (const char* property : kProperties) {
          if (const auto it = changed.find(property); it != changed.end()) {
            take(property, it->second);
          } else if (std::ranges::contains(invalidated, property)) {
            get(property);
          }
        }
      });

  refresh();
}

LockNoticeClient::~LockNoticeClient() = default;

void LockNoticeClient::setChangeCallback(std::function<void()> callback) { m_changeCallback = std::move(callback); }

void LockNoticeClient::refresh() {
  for (const char* property : kProperties) {
    get(property);
  }
}

void LockNoticeClient::get(const char* property) {
  m_shell->callMethodAsync("Get")
      .onInterface(kPropertiesInterface)
      .withArguments(std::string{kShellInterface}, std::string{property})
      .uponReplyInvoke([this, property](std::optional<sdbus::Error> error, sdbus::Variant value) {
        if (error.has_value()) {
          kLog.debug("{} unavailable: {}", property, error->what());
          return;
        }
        take(property, value);
      });
}

void LockNoticeClient::take(const std::string& property, const sdbus::Variant& value) {
  try {
    if (property == lock_timer_wire::kProperty) {
      storeTimers(lock_timer_wire::decode(value.get<std::vector<lock_timer_wire::Timer>>()));
    } else if (property == lock_alarm_wire::kProperty) {
      storeAlarms(lock_alarm_wire::decode(value.get<std::vector<lock_alarm_wire::Alarm>>()));
    } else if (property == lock_call_wire::kProperty) {
      storeCalls(lock_call_wire::decode(value.get<std::vector<lock_call_wire::Call>>()));
    } else {
      store(lock_notice_wire::decode(value.get<std::vector<lock_notice_wire::Group>>()));
    }
  } catch (const sdbus::Error& e) {
    kLog.warn("{}: {}", property, e.what());
  }
}

LockTimers LockNoticeClient::timers() {
  return {
      .list = [this] { return m_timers; },
      .stop = [this](std::uint32_t id) { answer(lock_timer_wire::kStop, id); },
      .addMinute = [this](std::uint32_t id) { answer(lock_timer_wire::kAddMinute, id); },
      .alarms = [this] { return m_alarms; },
      .stopAlarm = [this](std::uint32_t id) { answer(lock_alarm_wire::kStop, id); },
      .snoozeAlarm = [this](std::uint32_t id) { answer(lock_alarm_wire::kSnooze, id); },
      .calls = [this] { return m_calls; },
      .answerCall = [this](std::uint32_t id) { answer(lock_call_wire::kAnswer, id); },
      .declineCall = [this](std::uint32_t id) { answer(lock_call_wire::kDecline, id); },
  };
}

void LockNoticeClient::answer(const char* method, std::uint32_t id) {
  m_shell->callMethodAsync(method).onInterface(kShellInterface).withArguments(id).uponReplyInvoke(
      [method](std::optional<sdbus::Error> error) {
        if (error.has_value()) {
          kLog.warn("{}: {}", method, error->what());
        }
      }
  );
}

void LockNoticeClient::storeTimers(std::vector<countdown::Item> timers) {
  m_timers = std::move(timers);
  kLog.debug("lock timers: {}", m_timers.size());
  if (m_changeCallback) {
    m_changeCallback();
  }
}

void LockNoticeClient::storeAlarms(std::vector<LockAlarm> alarms) {
  if (alarms == m_alarms) {
    return;
  }
  m_alarms = std::move(alarms);
  kLog.debug("lock alarms: {}", m_alarms.size());
  if (m_changeCallback) {
    m_changeCallback();
  }
}

void LockNoticeClient::storeCalls(std::vector<LockCall> calls) {
  if (calls == m_calls) {
    return;
  }
  m_calls = std::move(calls);
  kLog.debug("lock calls: {}", m_calls.size());
  if (m_changeCallback) {
    m_changeCallback();
  }
}

void LockNoticeClient::store(std::vector<LockNoticeGroup> groups) {
  if (groups == m_groups) {
    return;
  }
  m_groups = std::move(groups);
  kLog.debug("lock notices: {} groups", m_groups.size());
  if (m_changeCallback) {
    m_changeCallback();
  }
}
