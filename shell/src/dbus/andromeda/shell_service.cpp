#include "dbus/andromeda/shell_service.h"

#include "calculator/calculator_service.h"
#include "dbus/session_bus.h"
#include "core/deferred_call.h"
#include "notification/notification_manager.h"
#include "shell/lockscreen/lock_notice_wire.h"

#include <vector>

namespace {

  const sdbus::ServiceName kBusName{desk_calc::wire::kService};
  const sdbus::ObjectPath kObjectPath{desk_calc::wire::kPath};
  constexpr auto kInterface = desk_calc::wire::kService;

} // namespace

AndromedaShellService::AndromedaShellService(
    SessionBus& bus, NotificationManager& notifications, CalculatorService& calculator, std::function<bool(bool on)> setScreenPower,
    std::function<bool()> screenIsOff, std::function<bool()> lockFromPhone
)
    : m_notifications(notifications), m_calculator(calculator), m_setScreenPower(std::move(setScreenPower)),
      m_screenIsOff(std::move(screenIsOff)), m_screenOff(m_screenIsOff()), m_lockFromPhone(std::move(lockFromPhone)),
      m_doNotDisturb(notifications.doNotDisturb()) {
  bus.connection().requestName(kBusName);
  m_object = sdbus::createObject(bus.connection(), kObjectPath);
  m_calculatorWatch = NameOwnerWatch::name(bus.connection(), desk_calc::wire::kClient,
      [this](const std::string&, const std::string&, const std::string& owner) {
        m_calculator.cancel(desk_calc::Consumer::App);
        m_calculatorOwner = owner;
        m_calculatorSequence = 0;
        m_calculatorCommit = false;
      });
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
          sdbus::registerProperty(lock_notice_wire::kProperty).withGetter([this] {
            return lock_notice_wire::encode(m_lockNotices);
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

bool AndromedaShellService::isCalculatorClient() const {
  const auto message = m_object->getCurrentlyProcessedMessage();
  const char* sender = message.getSender();
  return sender != nullptr && !m_calculatorOwner.empty() && m_calculatorOwner == sender;
}

void AndromedaShellService::evaluateCalculation(
    sdbus::Result<desk_calc::wire::Output>&& reply, const desk_calc::wire::Input& input) {
  using namespace desk_calc;
  const auto request = wire::decode(input);
  if (!isCalculatorClient()) {
    reply.returnResults(wire::encode(Result{.status = Status::Busy}));
    return;
  }
  if ((request.angle != Angle::Degrees && request.angle != Angle::Radians)
      || (request.radix != 2 && request.radix != 8 && request.radix != 10 && request.radix != 16)
      || (request.wordSize != 8 && request.wordSize != 16 && request.wordSize != 32 && request.wordSize != 64)
      || request.locale.size() > 63) {
    reply.returnResults(wire::encode(Result{}));
    return;
  }
  if (request.sequence <= m_calculatorSequence || (m_calculatorCommit && !request.commit)) {
    reply.returnResults(wire::encode(Result{.status = Status::Superseded}));
    return;
  }
  m_calculatorSequence = request.sequence;
  m_calculatorCommit = request.commit;
  m_calculator.syncDefinitions();
  auto pending = std::make_shared<sdbus::Result<wire::Output>>(std::move(reply));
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
  if (isCalculatorClient() && sequence == m_calculatorSequence) {
    m_calculatorCommit = false;
    m_calculator.cancel(desk_calc::Consumer::App);
  }
}
