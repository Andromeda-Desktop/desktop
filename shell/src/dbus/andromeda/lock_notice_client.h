#pragma once

#include "dbus/name_owner_watch.h"
#include "lock_notice/lock_notice_groups.h"
#include "lock_notice/lock_timers.h"

#include <functional>
#include <memory>
#include <sdbus-c++/Types.h>
#include <vector>

class SessionBus;

namespace sdbus {
  class IProxy;
} // namespace sdbus

// Client of org.andromeda.Shell1 for `noctalia lock`: LockNotices, and LockTimers, LockAlarms and LockCalls with their answers. Empty
// while the shell is off the bus.
class LockNoticeClient {
public:
  explicit LockNoticeClient(SessionBus& bus);
  ~LockNoticeClient();

  void setChangeCallback(std::function<void()> callback);
  [[nodiscard]] const std::vector<LockNoticeGroup>& groups() const noexcept { return m_groups; }
  // For LockScreen::setTimers(); it must not outlive this client.
  [[nodiscard]] LockTimers timers();

private:
  void refresh();
  void get(const char* property);
  void take(const std::string& property, const sdbus::Variant& value);
  void store(std::vector<LockNoticeGroup> groups);
  void storeTimers(std::vector<countdown::Item> timers);
  void storeAlarms(std::vector<LockAlarm> alarms);
  void storeCalls(std::vector<LockCall> calls);
  void answer(const char* method, std::uint32_t id);

  NameOwnerWatch m_ownerMatch;
  std::unique_ptr<sdbus::IProxy> m_shell;
  std::vector<LockNoticeGroup> m_groups;
  std::vector<countdown::Item> m_timers;
  std::vector<LockAlarm> m_alarms;
  std::vector<LockCall> m_calls;
  std::function<void()> m_changeCallback;
};
