#include "countdown/countdown_service.h"

#include "cli/schema_msg.h"
#include "config/config_service.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "i18n/i18n.h"
#include "ipc/ipc_service.h"
#include "notification/notification_manager.h"
#include "time/time_format.h"
#include "util/json_text.h"
#include "util/string_utils.h"

#include <algorithm>
#include <charconv>
#include <format>
#include <nlohmann/json.hpp>
#include <ranges>
#include <utility>

namespace {

  using namespace std::chrono_literals;

  constexpr Logger kLog("countdown");

  constexpr std::string_view kOwner = "timers";
  constexpr std::string_view kSaved = "running";

  // The wait runs on a clock that stops in sleep, so it looks at the real one at least this often.
  constexpr std::chrono::milliseconds kLongestWait = 1min;
  // The alarm sound is a short one: it plays again until the timer is answered, and at most this long.
  constexpr std::chrono::milliseconds kRingEvery = 2s;
  constexpr std::chrono::milliseconds kRingFor = 1min;
  // Later than this (the computer slept) the sound plays once, as whoever opened the lid is there already.
  constexpr std::chrono::milliseconds kLate = 30s;
  constexpr std::chrono::milliseconds kOneMore = 1min;

  constexpr std::chrono::milliseconds kPopUpEvery = 200ms;
  constexpr int kPopUpTries = 50;

  constexpr std::string_view kStop = "stop";
  constexpr std::string_view kMore = "more";

  std::optional<std::uint32_t> parseId(std::string_view text) {
    std::uint32_t id = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), id);
    return error == std::errc{} && end == text.data() + text.size() && !text.empty() ? std::optional(id) : std::nullopt;
  }

} // namespace

CountdownService::CountdownService(ConfigService& config, NotificationManager& notifications)
    : m_config(config), m_notifications(notifications) {}

void CountdownService::initialize(Hooks hooks) {
  if (m_ready) {
    return;
  }
  m_hooks = std::move(hooks);
  m_bootId = countdown::bootId();
  m_timers = countdown::List::restore(m_config.stateString(kOwner, kSaved).value_or(""), m_bootId, now());
  m_ready = true;

  const auto timerOf = [this](std::uint32_t notification) -> std::optional<std::uint32_t> {
    const auto shown = std::ranges::find(m_shown, notification, [](const auto& entry) { return entry.second; });
    return shown == m_shown.end() ? std::nullopt : std::optional(shown->first);
  };
  m_notifications.addInternalActionCallback(
      [this, timerOf](std::uint32_t id, const std::string& action, const std::string& /*token*/, const std::string& /*sender*/) {
        if (const auto timer = timerOf(id); timer.has_value()) {
          (void)(action == kMore ? add(*timer, kOneMore) : stop(*timer));
        }
      }
  );
  // Closed without a button is an answer too: the user saw it. One that ran out (a notification rule cuts its time) is not.
  m_notifications.addCloseObserver([this, timerOf](std::uint32_t id, CloseReason reason, const std::string& /*sender*/) {
    if (const auto timer = timerOf(id); timer.has_value() && reason != CloseReason::Expired) {
      (void)stop(*timer);
    }
  });

  comeBack();
}

void CountdownService::comeBack() {
  const auto next = m_timers.nextEnd();
  const bool waits = m_timers.has(countdown::State::Done) || (next.has_value() && *next <= now().boot);
  // The island is built after the services, and a notification that comes before it never pops up. Without an island
  // (the bar may have none) it goes to the notification center.
  if (waits && !m_hooks.canPopUp() && m_popUpTries < kPopUpTries) {
    ++m_popUpTries;
    m_popUpWait.start(kPopUpEvery, [this] { comeBack(); });
    return;
  }
  for (const countdown::Item& timer : m_timers.sorted()) {
    if (timer.state == countdown::State::Done && !m_shown.contains(timer.id)) {
      show(timer);
      if (countdown::late(timer, now()) <= kLate && !rings()) {
        ring();
        notifyChanged();
      }
    }
  }
  check();
}

void CountdownService::check() {
  if (!m_ready) {
    return;
  }
  const countdown::Clock at = now();
  const bool moved = m_timers.followWallClock(at);
  const auto ended = m_timers.expire(at);
  bool loud = false;
  for (const std::uint32_t id : ended) {
    const countdown::Item timer = *m_timers.find(id);
    kLog.info("timer #{} ended {} ms ago", id, countdown::late(timer, at).count());
    loud = loud || countdown::late(timer, at) <= kLate;
    show(timer);
  }
  if (loud) {
    ring();
  } else if (!ended.empty() && m_hooks.ring) {
    m_hooks.ring();
  }
  if (moved || !ended.empty()) {
    save();
    notifyChanged();
  }
  arm();
}

void CountdownService::arm() {
  const auto next = m_timers.nextEnd();
  if (!next.has_value()) {
    m_next.stop();
    return;
  }
  m_next.start(std::clamp(*next - now().boot, std::chrono::milliseconds::zero(), kLongestWait), [this] { check(); });
}

void CountdownService::save() {
  if (!m_config.setStateString(kOwner, kSaved, m_timers.store(m_bootId))) {
    kLog.warn("the timers were not saved; a restart loses them");
  }
}

void CountdownService::notifyChanged() {
  for (const auto& callback : m_changed) {
    callback();
  }
}

std::optional<std::uint32_t> CountdownService::start(std::chrono::milliseconds total, std::string_view name) {
  const auto id = m_timers.start(total, name, now());
  if (id.has_value()) {
    save();
    arm();
    notifyChanged();
  }
  return id;
}

bool CountdownService::pause(std::uint32_t id) {
  if (!m_timers.pause(id, now())) {
    return false;
  }
  save();
  arm();
  notifyChanged();
  return true;
}

bool CountdownService::resume(std::uint32_t id) {
  if (!m_timers.resume(id, now())) {
    return false;
  }
  save();
  arm();
  notifyChanged();
  return true;
}

bool CountdownService::add(std::uint32_t id, std::chrono::milliseconds more) {
  if (!m_timers.add(id, more, now())) {
    return false;
  }
  save();
  arm();
  hide(id);
  notifyChanged();
  return true;
}

bool CountdownService::stop(std::uint32_t id) {
  if (!m_timers.stop(id)) {
    return false;
  }
  save();
  arm();
  hide(id);
  notifyChanged();
  return true;
}

bool CountdownService::keepsAwake() const {
  // A ring nobody answers lets the computer sleep once its sound is over.
  return m_timers.has(countdown::State::Running) || rings();
}

std::string CountdownService::endText(const countdown::Item& timer) const {
  return formatLocalUnixTime(
      std::chrono::floor<std::chrono::seconds>(timer.end.wall).count(), m_config.config().shell.timeFormat
  );
}

std::string CountdownService::title(const countdown::Item& timer) {
  return timer.name.empty() ? i18n::tr("timer.unnamed", "length", countdown::lengthText(timer.total)) : timer.name;
}

void CountdownService::show(const countdown::Item& timer) {
  NotificationRequest request;
  request.appName = i18n::tr("timer.title");
  request.summary = timer.name.empty() ? i18n::tr("timer.done") : i18n::tr("timer.done-named", "name", timer.name);
  const std::string length = countdown::lengthText(timer.total);
  const auto late = std::chrono::floor<std::chrono::minutes>(countdown::late(timer, now()));
  request.body = late > 0min
      ? i18n::tr("timer.ended-late", "length", length, "time", endText(timer), "late", formatDuration(late))
      : i18n::tr("timer.ended", "length", length, "time", endText(timer));
  request.origin = NotificationOrigin::Internal;
  // The user set it for this moment, so it shows in a Focus and over a full screen window, as an alarm clock does.
  request.dndPolicy = NotificationDndPolicy::Bypass;
  request.category = std::string(kAlarmCategory);
  request.timeout = 0;
  request.suppressSound = true;
  // In the notification center too, so one the pop-up left (another came over it) can still be answered.
  request.persistInHistory = true;
  request.icon = std::string("andromeda-glyph:hourglass");
  request.actions = {
      std::string(kStop), i18n::tr("timer.stop"), std::string(kMore), i18n::tr("timer.one-more")
  };
  if (const std::uint32_t id = m_notifications.addOrReplace(std::move(request)); id != 0) {
    m_shown[timer.id] = id;
  }
}

void CountdownService::hide(std::uint32_t id) {
  if (const auto shown = m_shown.extract(id); !shown.empty()) {
    // Deferred: the answer may come from inside the notification's own action or close.
    DeferredCall::callLaterIfAlive(m_alive, [this, notification = shown.mapped()] {
      (void)m_notifications.close(notification);
      m_notifications.removeHistoryEntry(notification);
    });
  }
  if (!m_timers.has(countdown::State::Done)) {
    stopRinging();
  }
}

void CountdownService::ring() {
  if (!m_hooks.ring) {
    return;
  }
  m_hooks.ring();
  m_ringAgain.startRepeating(kRingEvery, m_hooks.ring);
  m_ringEnd.start(kRingFor, [this] {
    stopRinging();
    notifyChanged();
  });
}

void CountdownService::stopRinging() {
  m_ringAgain.stop();
  m_ringEnd.stop();
}

void CountdownService::registerIpc(IpcService& ipc) {
  namespace msg = noctalia::cli::msg;
  ipc.bind(msg::timerStart, [this](const std::string& args) -> std::string {
    const auto typed = countdown::typed("timer " + args, "timer");
    if (!typed.has_value()) {
      return "error: timer-start requires a time from 1 second to 24 hours, such as 10, 90s or 1h20\n";
    }
    const auto id = start(typed->total, typed->name);
    return id.has_value() ? std::format("{}\n", *id) : "error: there are too many timers\n";
  });
  const auto withId = [this](auto change) {
    return [this, change](const std::string& args) -> std::string {
      const auto id = parseId(StringUtils::trim(args));
      return id.has_value() && change(*id) ? "ok\n" : "error: no such timer\n";
    };
  };
  ipc.bind(msg::timerPause, withId([this](std::uint32_t id) { return pause(id) || resume(id); }));
  ipc.bind(msg::timerAdd, withId([this](std::uint32_t id) { return add(id, kOneMore); }));
  ipc.bind(msg::timerStop, withId([this](std::uint32_t id) { return stop(id); }));
  ipc.bind(msg::timerStatus, [this](const std::string&) -> std::string {
    auto out = nlohmann::json::array();
    const countdown::Clock at = now();
    for (const countdown::Item& timer : m_timers.sorted()) {
      out.push_back({
          {"id", timer.id},
          {"name", timer.name},
          {"state", timer.state == countdown::State::Running      ? "running"
                        : timer.state == countdown::State::Paused ? "paused"
                                                                  : "done"},
          {"total", timer.total.count() / 1000},
          {"left", std::chrono::ceil<std::chrono::seconds>(countdown::left(timer, at)).count()},
      });
    }
    return jsonText(out) + "\n";
  });
}
