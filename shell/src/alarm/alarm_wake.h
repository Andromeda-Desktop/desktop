#pragma once

#include "dbus/name_owner_watch.h"
#include "protocols/ipc_channel.h"

#include <chrono>
#include <functional>
#include <memory>
#include <optional>

class LogindService;
class SystemBus;
namespace sdbus {
  class IProxy;
}

// Has System1 wake the computer from sleep for the next alarm (Login.WakeAt), and keeps a closed laptop awake while an
// alarm rings: logind puts it back to sleep half a minute after the wake otherwise.
class AlarmWake {
public:
  // `able` hears whether this computer has a clock that can wake it, at the start and when that changes.
  AlarmWake(SystemBus& bus, LogindService& logind, std::function<void(bool)> able);
  ~AlarmWake();

  AlarmWake(const AlarmWake&) = delete;
  AlarmWake& operator=(const AlarmWake&) = delete;

  // `wake`: when to wake next, nullopt = never. `stayAwake`: the lid does not send it to sleep.
  void follow(std::optional<std::chrono::milliseconds> wake, bool stayAwake);

private:
  void send();
  void holdLid();

  LogindService& m_logind;
  std::function<void(bool)> m_able;
  std::unique_ptr<sdbus::IProxy> m_login;
  std::optional<std::chrono::milliseconds> m_wake;
  bool m_running = false; // System1 is there
  bool m_stayAwake = false;
  bool m_asked = false; // for the lid; the answer is on its way
  ipc::Fd m_lid;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
  NameOwnerWatch m_owner;
};
