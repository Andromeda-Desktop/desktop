#pragma once

#include <chrono>
#include <functional>
#include <memory>
#include "calculator/calculation_wire.h"
#include "dbus/name_owner_watch.h"
#include "lock_notice/lock_notice_groups.h"

#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <vector>

class SessionBus;
class CalculatorService;
class AlarmService;
class CountdownService;
struct LockAlarm;
struct LockCall;
class NotificationManager;

// What the lock screen shows of the alarms that ring.
[[nodiscard]] std::vector<LockAlarm> lockAlarms(const AlarmService& alarms);
[[nodiscard]] std::vector<LockCall> lockCalls(const NotificationManager& notifications);
// What the call's own button does; nothing once it rings no more.
void answerLockCall(NotificationManager& notifications, std::uint32_t id, bool accept);

// org.andromeda.Shell1: what Andromeda Link's link-session needs from the shell. Do Not Disturb, read and set, with
// PropertiesChanged; ScreenOff and ScreenOn(), with the read-only ScreenOff (every output off) and PropertiesChanged;
// LockFromPhone(). For the `noctalia lock` process: LockNotices (read-only, the
// unseen notification groups the lock screen shows, no content; lock_notice_wire.h) and LockTimers (the user's timers;
// lock_timer_wire.h), with PropertiesChanged; StopTimer(id) and AddTimerMinute(id). For the Time app also
// PauseTimer(id), ResumeTimer(id) and StartTimer(ms, name) -> id, 0 when it set none. LockAlarms (those that ring;
// lock_alarm_wire.h), with PropertiesChanged; StopAlarm(id) and SnoozeAlarm(id). LockCalls (those that ring in apps;
// lock_call_wire.h), with PropertiesChanged; AnswerCall(id) and DeclineCall(id).
// For the Viewer: SearchWeb(s text, s activation_token) and ReadText(s) on text selected in a picture or a document.
class AndromedaShellService {
public:
  // What SearchWeb and ReadText hand their text to; each returns false when that cannot be done now.
  struct TextActions {
    // An empty token: the caller has none.
    std::function<bool(const std::string& text, const std::string& activationToken)> searchWeb;
    std::function<bool(const std::string& text)> readText;
  };

  AndromedaShellService(
      SessionBus& bus, NotificationManager& notifications, CalculatorService& calculator,
      CountdownService& timers, AlarmService& alarms, std::function<bool(bool on)> setScreenPower,
      std::function<bool()> screenIsOff, std::function<bool()> lockFromPhone, TextActions textActions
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
  struct QueuedEvaluation {
    std::string sender;
    desk_calc::wire::Input input;
    std::shared_ptr<sdbus::Result<desk_calc::wire::Output>> reply;
  };

  // Throws unless the Viewer sent the call and the text is neither blank nor longer than the method takes.
  void useText(const std::string& text, bool tooLong, const std::function<bool(const std::string&)>& use);
  [[nodiscard]] bool isCalculatorClient() const;
  void calculatorOwnerChanged(const std::string& owner);
  void evaluateCalculation(sdbus::Result<desk_calc::wire::Output>&& reply, const desk_calc::wire::Input& input);
  void runCalculation(const std::string& sender, std::shared_ptr<sdbus::Result<desk_calc::wire::Output>> reply,
      const desk_calc::wire::Input& input);
  void cancelCalculation(std::uint64_t sequence);

  SessionBus& m_bus;
  TextActions m_textActions;
  NotificationManager& m_notifications;
  CalculatorService& m_calculator;
  NameOwnerWatch m_calculatorWatch;
  std::string m_calculatorOwner;
  std::uint64_t m_calculatorSequence = 0;
  bool m_calculatorCommit = false;
  std::chrono::steady_clock::time_point m_calculatorCommitUntil;
  // Calls that arrive before the first report of the Calculator's owner: the bus has not told us yet who it is.
  bool m_calculatorOwnerKnown = false;
  std::vector<QueuedEvaluation> m_calculatorQueue;
  std::function<bool(bool on)> m_setScreenPower;
  std::function<bool()> m_screenIsOff;
  bool m_screenOff;
  std::function<bool()> m_lockFromPhone;
  std::unique_ptr<sdbus::IObject> m_object;
  bool m_doNotDisturb;
  std::vector<LockNoticeGroup> m_lockNotices;
  std::vector<LockCall> m_lockCalls;
  bool m_lockNoticesPending = false;
  int m_eventToken = 0;
  int m_unreadToken = 0;
  std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
};
