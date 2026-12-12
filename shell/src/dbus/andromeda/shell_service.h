#pragma once

#include <functional>
#include <memory>
#include "calculator/calculation_wire.h"
#include "dbus/name_owner_watch.h"
#include "shell/lockscreen/lock_notice_groups.h"

#include <sdbus-c++/sdbus-c++.h>
#include <vector>

class SessionBus;
class CalculatorService;
class NotificationManager;

// org.andromeda.Shell1: what Andromeda Link's link-session needs from the shell. Do Not Disturb, read and set, with
// PropertiesChanged; ScreenOff and ScreenOn(), with the read-only ScreenOff (every output off) and PropertiesChanged;
// LockFromPhone(). For the `noctalia lock` process: LockNotices (read-only, the
// unseen notification groups the lock screen shows, no content; lock_notice_wire.h), with PropertiesChanged.
class AndromedaShellService {
public:
  AndromedaShellService(
      SessionBus& bus, NotificationManager& notifications, CalculatorService& calculator, std::function<bool(bool on)> setScreenPower,
      std::function<bool()> screenIsOff, std::function<bool()> lockFromPhone
  );
  ~AndromedaShellService();
  AndromedaShellService(const AndromedaShellService&) = delete;
  AndromedaShellService& operator=(const AndromedaShellService&) = delete;

  // Call after any notification state change; signals only a Do Not Disturb change.
  void notificationStateChanged();
  // Call after any output power change; signals only a change of ScreenOff.
  void screenPowerChanged();

private:
  void scheduleLockNotices();
  [[nodiscard]] bool isCalculatorClient() const;
  void evaluateCalculation(sdbus::Result<desk_calc::wire::Output>&& reply, const desk_calc::wire::Input& input);
  void cancelCalculation(std::uint64_t sequence);

  NotificationManager& m_notifications;
  CalculatorService& m_calculator;
  NameOwnerWatch m_calculatorWatch;
  std::string m_calculatorOwner;
  std::uint64_t m_calculatorSequence = 0;
  bool m_calculatorCommit = false;
  std::function<bool(bool on)> m_setScreenPower;
  std::function<bool()> m_screenIsOff;
  bool m_screenOff;
  std::function<bool()> m_lockFromPhone;
  std::unique_ptr<sdbus::IObject> m_object;
  bool m_doNotDisturb;
  std::vector<LockNoticeGroup> m_lockNotices;
  bool m_lockNoticesPending = false;
  int m_eventToken = 0;
  int m_unreadToken = 0;
  std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
};
