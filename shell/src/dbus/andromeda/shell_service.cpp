#include "dbus/andromeda/shell_service.h"

#include "alarm/alarm_service.h"
#include "calculator/calculator_service.h"
#include "countdown/countdown_service.h"
#include "dbus/caller.h"
#include "dbus/session_bus.h"
#include "core/deferred_call.h"
#include "lock_notice/lock_alarm_wire.h"
#include "lock_notice/lock_call_wire.h"
#include "lock_notice/lock_notice_wire.h"
#include "lock_notice/lock_timer_wire.h"
#include "notification/notification_manager.h"
#include "protocols/bus_names.h"
#include "util/string_utils.h"

#include <algorithm>
#include <string_view>
#include <vector>

namespace {

  const sdbus::ServiceName kBusName{desk_calc::wire::kService};
  const sdbus::ObjectPath kObjectPath{desk_calc::wire::kPath};
  constexpr auto kInterface = desk_calc::wire::kService;
  static_assert(std::string_view{desk_calc::wire::kService} == busname::kShell);
  constexpr auto kViewer = "dev.andromeda.Viewer";
  constexpr std::size_t kMaxSearchBytes = 2000;
  constexpr std::size_t kMaxReadCharacters = 100'000;

  // The text is valid UTF-8, as the bus takes no other.
  std::size_t characters(std::string_view text) {
    return static_cast<std::size_t>(std::ranges::count_if(text, [](char byte) {
      return (static_cast<unsigned char>(byte) & 0xC0U) != 0x80U;
    }));
  }

} // namespace

std::vector<LockAlarm> lockAlarms(const AlarmService& alarms) {
  std::vector<LockAlarm> out;
  for (const alarms::Alarm& alarm : alarms.ringing()) {
    out.push_back({.id = alarm.id, .name = alarm.name, .time = alarm.rings, .snooze = alarm.snooze});
  }
  return out;
}

std::vector<LockCall> lockCalls(const NotificationManager& notifications) {
  std::vector<LockCall> out;
  for (AppCall& call : notifications.calls()) {
    if (call.ringing) {
      out.push_back({.id = call.notification, .caller = std::move(call.caller), .app = std::move(call.app),
                     .declines = !call.end.empty()});
    }
  }
  return out;
}

void answerLockCall(NotificationManager& notifications, std::uint32_t id, bool accept) {
  for (const AppCall& call : notifications.calls()) {
    if (const std::string& key = accept ? call.answer : call.end; call.notification == id && call.ringing && !key.empty()) {
      (void)notifications.invokeAction(id, key, false);
      return;
    }
  }
}

AndromedaShellService::AndromedaShellService(
    SessionBus& bus, NotificationManager& notifications, CalculatorService& calculator,
    CountdownService& timers, AlarmService& alarms, std::function<bool(bool on)> setScreenPower,
    std::function<bool()> screenIsOff, std::function<bool()> lockFromPhone, TextActions textActions
)
    : m_bus(bus), m_textActions(std::move(textActions)), m_notifications(notifications), m_calculator(calculator),
      m_setScreenPower(std::move(setScreenPower)),
      m_screenIsOff(std::move(screenIsOff)), m_screenOff(m_screenIsOff()), m_lockFromPhone(std::move(lockFromPhone)),
      m_doNotDisturb(notifications.doNotDisturb()) {
  bus.connection().requestName(kBusName);
  m_object = sdbus::createObject(bus.connection(), kObjectPath);
  m_calculatorWatch = NameOwnerWatch::name(bus.connection(), desk_calc::wire::kClient,
      [this](const std::string&, const std::string&, const std::string& owner) { calculatorOwnerChanged(owner); });
  m_object
      ->addVTable(
          sdbus::registerProperty("DoNotDisturb")
              .withGetter([this] { return m_notifications.doNotDisturb(); })
              .withSetter([this](const bool& on) { m_notifications.setDoNotDisturb(on); }),
          sdbus::registerProperty("ScreenOff").withGetter([this] { return m_screenOff; }),
          sdbus::registerMethod("ScreenOff").implementedAs([this] {
            if (!m_setScreenPower(false)) {
              throw sdbus::Error(sdbus::Error::Name{"org.andromeda.Shell1.Error.Failed"}, "the outputs stayed on");
            }
          }),
          sdbus::registerMethod("ScreenOn").implementedAs([this] {
            if (!m_setScreenPower(true)) {
              throw sdbus::Error(sdbus::Error::Name{"org.andromeda.Shell1.Error.Failed"}, "the outputs stayed off");
            }
          }),
          // Any session client may call this: it only makes the lock stricter (biometrics and grace off).
          sdbus::registerMethod("LockFromPhone").implementedAs([this] {
            if (!m_lockFromPhone()) {
              throw sdbus::Error(sdbus::Error::Name{"org.andromeda.Shell1.Error.Failed"}, "the session did not lock");
            }
          }),
          sdbus::registerMethod("SearchWeb").implementedAs([this](const std::string& text, const std::string& token) {
            useText(text, text.size() > kMaxSearchBytes, [this, &token](const std::string& query) {
              return m_textActions.searchWeb(query, token);
            });
          }),
          sdbus::registerMethod("ReadText").implementedAs([this](const std::string& text) {
            useText(text, characters(text) > kMaxReadCharacters, m_textActions.readText);
          }),
          sdbus::registerProperty(lock_notice_wire::kProperty).withGetter([this] {
            return lock_notice_wire::encode(m_lockNotices);
          }),
          sdbus::registerProperty(lock_timer_wire::kProperty).withGetter([&timers] {
            return lock_timer_wire::encode(timers.timers().sorted());
          }),
          sdbus::registerMethod(lock_timer_wire::kStop).implementedAs([&timers](std::uint32_t id) { (void)timers.stop(id); }),
          sdbus::registerMethod(lock_timer_wire::kAddMinute).implementedAs([&timers](std::uint32_t id) {
            (void)timers.add(id, std::chrono::minutes(1));
          }),
          sdbus::registerMethod(lock_timer_wire::kPause).implementedAs([&timers](std::uint32_t id) { (void)timers.pause(id); }),
          sdbus::registerMethod(lock_timer_wire::kResume).implementedAs([&timers](std::uint32_t id) { (void)timers.resume(id); }),
          sdbus::registerMethod(lock_timer_wire::kStart).implementedAs([&timers](std::int64_t ms, const std::string& name) {
            return timers.start(std::chrono::milliseconds(ms), name).value_or(0U);
          }),
          sdbus::registerProperty(lock_alarm_wire::kProperty).withGetter([&alarms] {
            return lock_alarm_wire::encode(lockAlarms(alarms));
          }),
          sdbus::registerMethod(lock_alarm_wire::kStop).implementedAs([&alarms](std::uint32_t id) { (void)alarms.stop(id); }),
          sdbus::registerMethod(lock_alarm_wire::kSnooze).implementedAs([&alarms](std::uint32_t id) {
            (void)alarms.snooze(id);
          }),
          sdbus::registerProperty(lock_call_wire::kProperty).withGetter([this] {
            return lock_call_wire::encode(lockCalls(m_notifications));
          }),
          sdbus::registerMethod(lock_call_wire::kAnswer).implementedAs([this](std::uint32_t id) {
            answerLockCall(m_notifications, id, true);
          }),
          sdbus::registerMethod(lock_call_wire::kDecline).implementedAs([this](std::uint32_t id) {
            answerLockCall(m_notifications, id, false);
          }),
          sdbus::registerMethod(desk_calc::wire::kEvaluate).implementedAs(
              [this](sdbus::Result<desk_calc::wire::Output>&& reply, const desk_calc::wire::Input& input) {
                evaluateCalculation(std::move(reply), input);
              }),
          sdbus::registerMethod(desk_calc::wire::kCancel).implementedAs(
              [this](std::uint64_t sequence) { cancelCalculation(sequence); }),
          sdbus::registerMethod(desk_calc::wire::kRefresh).implementedAs(
              [this](sdbus::Result<std::uint8_t>&& result) {
                if (!isCalculatorClient()) {
                  result.returnResults(static_cast<std::uint8_t>(desk_calc::RateStatus::Failed));
                  return;
                }
                auto pending = std::make_shared<sdbus::Result<std::uint8_t>>(std::move(result));
                m_calculator.refreshRates([pending, alive = std::weak_ptr<bool>(m_alive)](desk_calc::RateStatus status) {
                  if (!alive.expired()) {
                    pending->returnResults(static_cast<std::uint8_t>(status));
                  }
                });
              })
      )
      .forInterface(kInterface);
  m_lockNotices = groupUnseenNotices(m_notifications.history());
  // A replace keeps the unread count but can change a group's icon or time, so both hooks feed it.
  m_eventToken = m_notifications.addEventCallback([this](const Notification&, NotificationEvent) {
    scheduleLockNotices();
  });
  m_unreadToken = m_notifications.addUnreadCountCallback([this] { scheduleLockNotices(); });
  const auto changed = [this](const char* property) {
    return [this, property, alive = std::weak_ptr<bool>(m_alive)] {
      if (!alive.expired()) {
        m_object->emitPropertiesChangedSignal(
            kInterface, std::vector<sdbus::PropertyName>{sdbus::PropertyName{property}}
        );
      }
    };
  };
  timers.addChangeCallback(changed(lock_timer_wire::kProperty));
  alarms.addChangeCallback(changed(lock_alarm_wire::kProperty));
}

AndromedaShellService::~AndromedaShellService() {
  m_notifications.removeEventCallback(m_eventToken);
  m_notifications.removeUnreadCountCallback(m_unreadToken);
}

void AndromedaShellService::scheduleLockNotices() {
  if (m_lockNoticesPending) {
    return;
  }
  m_lockNoticesPending = true;
  DeferredCall::callLater([this, alive = std::weak_ptr<bool>(m_alive)] {
    if (alive.expired()) {
      return;
    }
    m_lockNoticesPending = false;
    if (std::vector<LockCall> calls = lockCalls(m_notifications); calls != m_lockCalls) {
      m_lockCalls = std::move(calls);
      m_object->emitPropertiesChangedSignal(
          kInterface, std::vector<sdbus::PropertyName>{sdbus::PropertyName{lock_call_wire::kProperty}}
      );
    }
    std::vector<LockNoticeGroup> now = groupUnseenNotices(m_notifications.history());
    if (now == m_lockNotices) {
      return;
    }
    m_lockNotices = std::move(now);
    m_object->emitPropertiesChangedSignal(
        kInterface, std::vector<sdbus::PropertyName>{sdbus::PropertyName{lock_notice_wire::kProperty}}
    );
  });
}

void AndromedaShellService::notificationStateChanged() {
  const bool now = m_notifications.doNotDisturb();
  if (now == m_doNotDisturb) {
    return;
  }
  m_doNotDisturb = now;
  scheduleLockNotices(); // it holds a ringing call back
  m_object->emitPropertiesChangedSignal(
      kInterface, std::vector<sdbus::PropertyName>{sdbus::PropertyName{"DoNotDisturb"}}
  );
}

void AndromedaShellService::screenPowerChanged() {
  const bool now = m_screenIsOff();
  if (now == m_screenOff) {
    return;
  }
  m_screenOff = now;
  m_object->emitPropertiesChangedSignal(kInterface, std::vector<sdbus::PropertyName>{sdbus::PropertyName{"ScreenOff"}});
}

void AndromedaShellService::useText(
    const std::string& text, bool tooLong, const std::function<bool(const std::string&)>& use
) {
  requireNameOwner(m_bus.connection(), kViewer);
  if (tooLong) {
    throw sdbus::Error(sdbus::Error::Name{"org.andromeda.Shell1.Error.TooLong"}, "the text is too long");
  }
  if (StringUtils::isBlank(text)) {
    throw sdbus::Error(sdbus::Error::Name{"org.andromeda.Shell1.Error.Empty"}, "there is no text");
  }
  if (!use(text)) {
    throw sdbus::Error(sdbus::Error::Name{"org.andromeda.Shell1.Error.Failed"}, "that cannot be done now");
  }
}

bool AndromedaShellService::isCalculatorClient() const {
  const auto message = m_object->getCurrentlyProcessedMessage();
  const char* sender = message.getSender();
  return sender != nullptr && !m_calculatorOwner.empty() && m_calculatorOwner == sender;
}

void AndromedaShellService::calculatorOwnerChanged(const std::string& owner) {
  m_calculator.cancel(desk_calc::Consumer::App);
  m_calculatorOwner = owner;
  m_calculatorSequence = 0;
  m_calculatorCommit = false;
  m_calculatorOwnerKnown = true;
  for (auto& queued : std::exchange(m_calculatorQueue, {})) {
    runCalculation(queued.sender, std::move(queued.reply), queued.input);
  }
}

void AndromedaShellService::evaluateCalculation(
    sdbus::Result<desk_calc::wire::Output>&& reply, const desk_calc::wire::Input& input) {
  using namespace desk_calc;
  const auto message = m_object->getCurrentlyProcessedMessage();
  const char* sender = message.getSender();
  auto pending = std::make_shared<sdbus::Result<wire::Output>>(std::move(reply));
  if (sender == nullptr) {
    pending->returnResults(wire::encode(Result{.status = Status::Busy}));
    return;
  }
  if (m_calculatorOwnerKnown) {
    runCalculation(sender, std::move(pending), input);
    return;
  }
  // The bus has not reported the Calculator's owner yet (the shell just started): hold the call until it does,
  // the newest one per sender, so the app never gets a Busy it has no reason to retry.
  const auto same = std::ranges::find(m_calculatorQueue, sender, &QueuedEvaluation::sender);
  if (same != m_calculatorQueue.end()) {
    same->reply->returnResults(wire::encode(Result{.status = Status::Superseded}));
    *same = QueuedEvaluation{sender, input, std::move(pending)};
  } else if (m_calculatorQueue.size() < 8) {
    m_calculatorQueue.push_back({sender, input, std::move(pending)});
  } else {
    pending->returnResults(wire::encode(Result{.status = Status::Busy}));
  }
}

void AndromedaShellService::runCalculation(
    const std::string& sender, std::shared_ptr<sdbus::Result<desk_calc::wire::Output>> pending,
    const desk_calc::wire::Input& input) {
  using namespace desk_calc;
  const auto request = wire::decode(input);
  if (m_calculatorOwner.empty() || m_calculatorOwner != sender) {
    pending->returnResults(wire::encode(Result{.status = Status::Busy}));
    return;
  }
  if ((request.angle != Angle::Degrees && request.angle != Angle::Radians)
      || (request.radix != 2 && request.radix != 8 && request.radix != 10 && request.radix != 16)
      || (request.wordSize != 8 && request.wordSize != 16 && request.wordSize != 32 && request.wordSize != 64)
      || request.locale.size() > 63) {
    pending->returnResults(wire::encode(Result{}));
    return;
  }
  const auto now = std::chrono::steady_clock::now();
  // A commit holds off previews until its reply, its Cancel, or the end of the app's wait for it.
  const bool commitOpen = m_calculatorCommit && now < m_calculatorCommitUntil;
  if (request.sequence <= m_calculatorSequence || (commitOpen && !request.commit)) {
    pending->returnResults(wire::encode(Result{.status = Status::Superseded}));
    return;
  }
  m_calculatorSequence = request.sequence;
  m_calculatorCommit = request.commit;
  m_calculatorCommitUntil = now + kReplyWait;
  m_calculator.syncDefinitions();
  m_calculator.submit(Consumer::App, request,
      [this, pending, alive = std::weak_ptr<bool>(m_alive), sequence = request.sequence, owner = m_calculatorOwner](Result result) {
        if (alive.expired()) {
          return;
        }
        if (owner == m_calculatorOwner && sequence == m_calculatorSequence) {
          m_calculatorCommit = false;
        }
        pending->returnResults(wire::encode(result));
      });
}

void AndromedaShellService::cancelCalculation(std::uint64_t sequence) {
  if (!m_calculatorOwnerKnown) {
    const char* sender = m_object->getCurrentlyProcessedMessage().getSender();
    const auto held = std::ranges::find_if(m_calculatorQueue, [&](const QueuedEvaluation& queued) {
      return sender != nullptr && queued.sender == sender && desk_calc::wire::decode(queued.input).sequence == sequence;
    });
    if (held != m_calculatorQueue.end()) {
      held->reply->returnResults(desk_calc::wire::encode(desk_calc::Result{.status = desk_calc::Status::Superseded}));
      m_calculatorQueue.erase(held);
    }
    return;
  }
  if (isCalculatorClient() && sequence == m_calculatorSequence) {
    m_calculatorCommit = false;
    m_calculator.cancel(desk_calc::Consumer::App);
  }
}
