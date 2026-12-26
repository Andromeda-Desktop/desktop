#include "server/sleep_watch.h"
#include "protocols/bus_names.h"

#include "core/log.h"

#include <algorithm>
#include <cstring>
#include <fcntl.h>
#include <systemd/sd-bus.h>
#include <unistd.h>
#include <wayland-server-core.h>

namespace andromeda {

  namespace {
    constexpr Logger kLog("sleep");
    constexpr const char* kLogind = "org.freedesktop.login1";
    constexpr const char* kLogindPath = "/org/freedesktop/login1";
    constexpr const char* kLogindManager = "org.freedesktop.login1.Manager";
    constexpr const char* kSystem1 = busname::kSystem1;
    constexpr const char* kLoginPath = "/org/andromeda/System1/Login";
    constexpr const char* kLogin = "org.andromeda.System1.Login";
    // System1 releases its delay this long before logind's InhibitDelayMaxUSec; the own lock uses the same budget.
    constexpr std::uint64_t kMarginUs = 500'000;
    constexpr std::uint64_t kLateLeadUs = 1'000'000;
    // Fits inside kLateLeadUs, so a panel that does not power off cannot outlast the hold budget.
    constexpr int kDarkenLimitMs = 500;
    // logind's end follows System1's within milliseconds, unless a driver holds the resume up.
    constexpr int kStalledMs = 1000;
  } // namespace

  SleepWatch::SleepWatch(
      wl_event_loop* loop, std::function<void(bool)> sleeping, std::function<void()> late,
      std::function<void()> darken, std::function<bool()> dark, std::function<void()> settled,
      std::function<void()> stalled, std::function<void()> resumed
  )
      : m_sleeping(std::move(sleeping)), m_late(std::move(late)), m_darken(std::move(darken)), m_dark(std::move(dark)),
        m_settled(std::move(settled)), m_stalled(std::move(stalled)), m_resumed(std::move(resumed)),
        m_bus(loop, bus::Kind::System) {
    if (m_bus.get() == nullptr) {
      kLog.warn("no system bus: the watchdog stays armed across sleep");
    }
    m_deadline = loop != nullptr ? wl_event_loop_add_timer(loop, onDeadline, this) : nullptr;
    m_bus.onChange([this](sd_bus* bus) {
      if (bus != nullptr) {
        follow();
      }
    });
    if (m_bus.get() != nullptr) {
      follow();
    }
  }

  void SleepWatch::follow() {
    sd_bus* bus = m_bus.get();
    if (m_deadline == nullptr
        || sd_bus_match_signal_async(
               bus, m_bus.keep(), kLogind, kLogindPath, kLogindManager, "PrepareForSleep", onLogindPrepare, nullptr,
               this
           ) < 0
        || sd_bus_match_signal_async(
               bus, m_bus.keep(), kSystem1, kLoginPath, kLogin, "PrepareForSleep", onSystem1Prepare, nullptr, this
           ) < 0
        || sd_bus_add_match_async(
               bus, m_bus.keep(),
               "type='signal',sender='org.freedesktop.DBus',member='NameOwnerChanged',arg0='org.andromeda.System1'",
               onOwnerChanged, nullptr, this
           ) < 0) {
      kLog.warn("cannot follow PrepareForSleep");
      return;
    }
    holdThroughSystem1();
    // A reopened bus may have missed the end of a sleep that was running when it closed.
    checkSleepEnded();
    m_bus.sent();
  }

  SleepWatch::~SleepWatch() {
    release();
    m_holdSlot = sd_bus_slot_unref(m_holdSlot);
    m_inhibitSlot = sd_bus_slot_unref(m_inhibitSlot);
    m_budgetSlot = sd_bus_slot_unref(m_budgetSlot);
    m_preparingSlot = sd_bus_slot_unref(m_preparingSlot);
    if (m_deadline != nullptr) {
      wl_event_source_remove(m_deadline);
    }
  }

  void SleepWatch::ready() {
    if (m_hold != Hold::Waiting) {
      return;
    }
    m_hold = Hold::Darkening;
    wl_event_source_timer_update(m_deadline, kDarkenLimitMs);
    m_darken();
    outputSettled();
  }

  void SleepWatch::outputSettled() {
    if (m_hold == Hold::Darkening && m_dark()) {
      m_hold = Hold::Dark;
      wl_event_source_timer_update(m_deadline, 1);
    }
  }

  void SleepWatch::endHold() {
    m_settled();
    m_hold = Hold::Released;
    wl_event_source_timer_update(m_deadline, 0);
    kLog.info("ready for sleep");
    // A sleep that never resumes leaves the stdio buffer unwritten: this line and the ones before it must reach the
    // file now, so the log shows how far the session got.
    requestLogFlush();
    if (m_relay == Relay::System1) {
      sd_bus_message* message = nullptr;
      if (sd_bus_message_new_method_call(m_bus.get(), &message, kSystem1, kLoginPath, kLogin, "SleepReady") < 0
          || sd_bus_message_set_expect_reply(message, 0) < 0
          || sd_bus_send(m_bus.get(), message, nullptr) < 0) {
        kLog.warn("cannot send SleepReady");
      }
      sd_bus_message_unref(message);
      m_bus.sent();
    } else {
      release();
    }
  }

  void SleepWatch::holdThroughSystem1() {
    m_holdSlot = sd_bus_slot_unref(m_holdSlot);
    if (sd_bus_call_method_async(
            m_bus.get(), &m_holdSlot, kSystem1, kLoginPath, kLogin, "HoldSleep", onHoldReply, this, ""
        )
        < 0) {
      holdThroughLogind();
    }
  }

  // A System1 that answers HoldSleep holds the only logind delay; without it the own lock takes its place.
  int SleepWatch::onHoldReply(sd_bus_message* reply, void* data, sd_bus_error* /*error*/) {
    auto* self = static_cast<SleepWatch*>(data);
    self->m_holdSlot = sd_bus_slot_unref(self->m_holdSlot);
    std::uint64_t budget = 0;
    if (sd_bus_message_is_method_error(reply, nullptr) || sd_bus_message_read(reply, "t", &budget) < 0) {
      kLog.info(
          "System1 holds no sleep for this session: {}",
          sd_bus_message_get_error(reply) != nullptr ? sd_bus_message_get_error(reply)->name : "bad reply"
      );
      self->holdThroughLogind();
      return 0;
    }
    self->m_relay = Relay::System1;
    self->m_budgetUs = budget;
    self->m_inhibitSlot = sd_bus_slot_unref(self->m_inhibitSlot);
    self->m_budgetSlot = sd_bus_slot_unref(self->m_budgetSlot);
    self->release();
    // System1 waits for this holder from now on, also in a sleep it announced before: that signal does not come again.
    if (self->m_hold == Hold::Awake) {
      self->readPreparing();
      self->m_bus.sent();
    }
    return 0;
  }

  void SleepWatch::holdThroughLogind() {
    m_relay = Relay::Logind;
    if (m_hold == Hold::Awake) {
      inhibit();
    }
    m_budgetSlot = sd_bus_slot_unref(m_budgetSlot);
    if (sd_bus_call_method_async(
            m_bus.get(), &m_budgetSlot, kLogind, kLogindPath, "org.freedesktop.DBus.Properties", "Get", onBudgetReply,
            this, "ss", kLogindManager, "InhibitDelayMaxUSec"
        )
        < 0) {
      kLog.warn("cannot read logind's InhibitDelayMaxUSec");
    }
  }

  int SleepWatch::onBudgetReply(sd_bus_message* reply, void* data, sd_bus_error* /*error*/) {
    auto* self = static_cast<SleepWatch*>(data);
    self->m_budgetSlot = sd_bus_slot_unref(self->m_budgetSlot);
    std::uint64_t max = 0;
    if (!sd_bus_message_is_method_error(reply, nullptr) && sd_bus_message_read(reply, "v", "t", &max) >= 0) {
      self->m_budgetUs = max > kMarginUs ? max - kMarginUs : 0;
    }
    return 0;
  }

  void SleepWatch::inhibit() {
    m_inhibitSlot = sd_bus_slot_unref(m_inhibitSlot);
    if (sd_bus_call_method_async(
            m_bus.get(), &m_inhibitSlot, kLogind, kLogindPath, kLogindManager, "Inhibit", onInhibitReply, this, "ssss",
            "sleep", "andromeda", "Lock the session before sleep", "delay"
        )
        < 0) {
      kLog.warn("cannot request a sleep delay lock");
    }
  }

  void SleepWatch::release() {
    if (m_lockFd >= 0) {
      close(m_lockFd);
      m_lockFd = -1;
    }
  }

  int SleepWatch::onInhibitReply(sd_bus_message* reply, void* data, sd_bus_error* /*error*/) {
    auto* self = static_cast<SleepWatch*>(data);
    self->m_inhibitSlot = sd_bus_slot_unref(self->m_inhibitSlot);
    int fd = -1;
    if (sd_bus_message_is_method_error(reply, nullptr) || sd_bus_message_read(reply, "h", &fd) < 0) {
      kLog.warn("logind refused a sleep delay lock");
      return 0;
    }
    self->release();
    if (self->m_relay == Relay::Logind && self->m_hold == Hold::Awake) {
      self->m_lockFd = fcntl(fd, F_DUPFD_CLOEXEC, 3);
    }
    return 0;
  }

  // NameOwnerChanged (s name, s old owner, s new owner): a new System1 knows no holders; a gone one holds nothing.
  int SleepWatch::onOwnerChanged(sd_bus_message* message, void* data, sd_bus_error* /*error*/) {
    auto* self = static_cast<SleepWatch*>(data);
    const char* name = nullptr;
    const char* oldOwner = nullptr;
    const char* newOwner = nullptr;
    if (sd_bus_message_read(message, "sss", &name, &oldOwner, &newOwner) < 0 || std::strcmp(name, kSystem1) != 0) {
      return 0;
    }
    if (*newOwner != '\0') {
      self->holdThroughSystem1();
    } else if (self->m_relay == Relay::System1) {
      self->holdThroughLogind();
    }
    // A System1 that left during a sleep may never relay its end, and a new one knows nothing of it.
    self->checkSleepEnded();
    self->m_bus.sent();
    return 0;
  }

  int SleepWatch::onLogindPrepare(sd_bus_message* message, void* data, sd_bus_error* /*error*/) {
    static_cast<SleepWatch*>(data)->prepare(Relay::Logind, message);
    return 0;
  }

  int SleepWatch::onSystem1Prepare(sd_bus_message* message, void* data, sd_bus_error* /*error*/) {
    static_cast<SleepWatch*>(data)->prepare(Relay::System1, message);
    return 0;
  }

  void SleepWatch::prepare(Relay from, sd_bus_message* message) {
    int start = 0;
    if (sd_bus_message_read(message, "b", &start) < 0) {
      return;
    }
    if (start != 0) {
      // Only the relay that holds the sleep starts one: System1 relays logind's start once its delay is set up.
      if (from == m_relay) {
        startSleep();
      }
      return;
    }
    // The session wakes with whichever source says it first; only logind knows that the kernel's resume is done.
    if (from == Relay::Logind) {
      endSleep("logind");
    } else {
      wakeSession("System1");
    }
  }

  void SleepWatch::startSleep() {
    // Already on its way: onPreparingReply() can find the same sleep just before its signal comes.
    if (m_hold == Hold::Waiting || m_hold == Hold::Darkening || m_hold == Hold::Dark) {
      return;
    }
    m_hold = Hold::Waiting;
    const std::uint64_t lateMs = (m_budgetUs > kLateLeadUs ? m_budgetUs - kLateLeadUs : 0) / 1000;
    wl_event_source_timer_update(m_deadline, static_cast<int>(std::max<std::uint64_t>(lateMs, 1)));
    m_sleeping(true);
  }

  void SleepWatch::checkSleepEnded() {
    if (m_hold != Hold::Awake) {
      readPreparing();
    }
  }

  void SleepWatch::readPreparing() {
    if (m_bus.get() == nullptr) {
      return;
    }
    m_preparingSlot = sd_bus_slot_unref(m_preparingSlot);
    if (sd_bus_call_method_async(
            m_bus.get(), &m_preparingSlot, kLogind, kLogindPath, "org.freedesktop.DBus.Properties", "Get",
            onPreparingReply, this, "ss", kLogindManager, "PreparingForSleep"
        )
        < 0) {
      kLog.warn("cannot read logind's PreparingForSleep");
    }
  }

  int SleepWatch::onPreparingReply(sd_bus_message* reply, void* data, sd_bus_error* /*error*/) {
    auto* self = static_cast<SleepWatch*>(data);
    self->m_preparingSlot = sd_bus_slot_unref(self->m_preparingSlot);
    int preparing = 1;
    if (sd_bus_message_is_method_error(reply, nullptr) || sd_bus_message_read(reply, "v", "b", &preparing) < 0) {
      return 0;
    }
    if (preparing == 0) {
      self->endSleep("logind's PreparingForSleep");
    } else if (self->m_hold == Hold::Awake && self->m_relay == Relay::System1) {
      kLog.info("a sleep was already on its way when this session began to hold sleeps");
      self->startSleep();
    }
    return 0;
  }

  void SleepWatch::wakeSession(const char* source) {
    if (m_hold == Hold::Awake || m_hold == Hold::Resuming || m_hold == Hold::Stalled) {
      return;
    }
    // The first line after a sleep: without it in the log, a hang shows no difference between a system that never
    // resumed and a session that froze after it did.
    kLog.info("sleep ended (from {})", source);
    m_hold = Hold::Resuming;
    wl_event_source_timer_update(m_deadline, kStalledMs);
    m_sleeping(false);
    requestLogSync();
  }

  void SleepWatch::endSleep(const char* source) {
    if (m_hold == Hold::Awake) {
      return;
    }
    wakeSession(source);
    m_hold = Hold::Awake;
    wl_event_source_timer_update(m_deadline, 0);
    m_resumed();
    if (m_relay == Relay::Logind) {
      inhibit();
    }
  }

  int SleepWatch::onDeadline(void* data) {
    auto* self = static_cast<SleepWatch*>(data);
    switch (self->m_hold) {
    case Hold::Waiting:
      kLog.warn("sleep hold budget nearly spent before the session was ready: blanking and locking");
      self->m_late();
      self->ready();
      break;
    case Hold::Darkening:
      kLog.warn("an output did not power off within {} ms: sleeping anyway", kDarkenLimitMs);
      self->endHold();
      break;
    case Hold::Dark:
      self->endHold();
      break;
    case Hold::Resuming:
      kLog.warn("the system's resume is not over {} ms after the session's", kStalledMs);
      self->m_hold = Hold::Stalled;
      self->m_stalled();
      break;
    case Hold::Awake:
    case Hold::Released:
    case Hold::Stalled:
      break;
    }
    return 0;
  }

} // namespace andromeda
