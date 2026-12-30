#include "alarm/alarm_service.h"

#include "cli/schema_msg.h"
#include "config/config_service.h"
#include "config/locale_settings.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "i18n/i18n.h"
#include "ipc/ipc_service.h"
#include "notification/notification_manager.h"
#include "time/time_format.h"
#include "util/json_text.h"
#include "util/string_utils.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <ctime>
#include <format>
#include <nlohmann/json.hpp>
#include <ranges>
#include <stdexcept>
#include <utility>

namespace {

  using namespace std::chrono_literals;
  using alarms::milliseconds;

  constexpr Logger kLog("alarm");

  constexpr std::string_view kOwner = "alarms";
  constexpr std::string_view kSaved = "list";
  constexpr std::string_view kSleepsThrough = "sleeps_through";

  // The wait runs on a clock that stops in sleep and does not see a set clock or another time zone, so it looks at the
  // real one at least this often.
  constexpr milliseconds kLongestWait = 1min;
  // The sounds are short ones: they play again until the alarm is answered.
  constexpr milliseconds kRingEvery = 2s;
  // A computer whose clock lost its battery starts years back until the network sets it.
  constexpr milliseconds kClockIsSet = 15min;

  // Drivers take some seconds to come back from sleep.
  constexpr milliseconds kWakeEarly = 15s;
  // An alarm this close keeps the computer awake.
  constexpr milliseconds kInAMoment = 1min;

  constexpr milliseconds kPopUpEvery = 200ms;
  constexpr int kPopUpTries = 50;

  constexpr std::string_view kStop = "stop";
  constexpr std::string_view kSnooze = "snooze";

  milliseconds read(clockid_t id) {
    timespec t{};
    ::clock_gettime(id, &t);
    return std::chrono::seconds(t.tv_sec)
        + std::chrono::duration_cast<milliseconds>(std::chrono::nanoseconds(t.tv_nsec));
  }

  std::optional<std::uint32_t> parseId(std::string_view text) {
    std::uint32_t id = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), id);
    return error == std::errc{} && end == text.data() + text.size() && !text.empty() ? std::optional(id) : std::nullopt;
  }

  std::string_view eventOf(std::string_view sound) {
    const auto it = std::ranges::find(alarms::kSounds, sound, &alarms::Sound::id);
    return it == std::ranges::end(alarms::kSounds) ? alarms::kSounds[0].event : it->event;
  }

  std::int64_t unixSeconds(milliseconds at) { return std::chrono::floor<std::chrono::seconds>(at).count(); }

} // namespace

AlarmService::Clock AlarmService::Clock::now() {
  Clock clock{.wall = read(CLOCK_REALTIME), .boot = read(CLOCK_BOOTTIME), .awake = read(CLOCK_MONOTONIC)};
  try {
    clock.zone = std::chrono::current_zone();
  } catch (const std::runtime_error&) {
    // No time zone database: UTC, as elsewhere in the shell.
  }
  return clock;
}

AlarmService::AlarmService(ConfigService& config, NotificationManager& notifications)
    : m_config(config), m_notifications(notifications) {}

alarms::Now AlarmService::now() const {
  const Clock clock = m_hooks.clock();
  return {.wall = clock.wall, .zone = clock.zone};
}

void AlarmService::initialize(Hooks hooks) {
  if (m_ready) {
    return;
  }
  m_hooks = std::move(hooks);
  m_alarms = alarms::List::restore(m_config.stateString(kOwner, kSaved).value_or(""));
  m_sleepsThrough = m_config.stateString(kOwner, kSleepsThrough) == "yes";
  if (!m_alarms.empty()) {
    m_checked = m_hooks.clock();
    m_hasChecked = true;
    if (m_checked.wall < m_alarms.savedAt()) {
      m_waitForClock = m_checked.boot + kClockIsSet;
    }
  }
  m_ready = true;

  const auto alarmOf = [this](std::uint32_t notification) -> std::optional<std::uint32_t> {
    const auto shown = std::ranges::find(m_shown, notification, [](const auto& entry) { return entry.second; });
    return shown == m_shown.end() ? std::nullopt : std::optional(shown->first);
  };
  // Closed without a button is an answer too: the user saw it. One that ran out (a notification rule cuts its time) is
  // not.
  m_notifications.addCloseObserver([this,
                                    alarmOf](std::uint32_t id, CloseReason reason, const std::string& /*sender*/) {
    if (const auto alarm = alarmOf(id); alarm.has_value() && reason != CloseReason::Expired) {
      (void)stop(*alarm);
    }
  });

  comeBack();
}

void AlarmService::comeBack() {
  const auto next = m_alarms.nextChange();
  const bool waits = m_alarms.has(alarms::State::Ringing) || (next.has_value() && *next <= now().wall);
  // The island is built after the services, and a notification that comes before it never pops up. Without an island
  // (the bar may have none) it goes to the notification center.
  if (waits && !m_hooks.canPopUp() && m_popUpTries < kPopUpTries) {
    ++m_popUpTries;
    m_popUpWait.start(kPopUpEvery, [this] { comeBack(); });
    return;
  }
  m_cameBack = true;
  check();
  // One that rang when the shell went away rings on.
  for (const alarms::Alarm& alarm : ringing()) {
    if (!m_shown.contains(alarm.id)) {
      show(alarm);
    }
  }
  followRinging();
}

void AlarmService::check() {
  if (!m_cameBack || m_alarms.empty()) {
    return;
  }
  const Clock at = m_hooks.clock();
  if (m_waitForClock.has_value()) {
    if (at.wall < m_alarms.savedAt() && at.boot < *m_waitForClock) {
      arm();
      return;
    }
    m_waitForClock.reset();
  }
  if (!m_hasChecked) {
    m_checked = at;
    m_hasChecked = true;
  }
  const Clock before = std::exchange(m_checked, at);
  const bool slept = (at.boot - at.awake) - (before.boot - before.awake) > 1s;
  if (const auto ring = m_alarms.nextRing();
      slept && m_canWake && ring.has_value() && std::chrono::abs(*ring - at.wall) <= kInAMoment) {
    setSleepsThrough(false);
  }
  const alarms::Step step = m_alarms.advance({.wall = at.wall, .zone = at.zone});
  for (const std::uint32_t id : step.quiet) {
    hide(id);
  }
  for (const std::uint32_t id : step.rang) {
    const alarms::Alarm& alarm = *m_alarms.find(id);
    kLog.info("alarm #{} rings, {} ms after its time", id, (at.wall - alarm.rings).count());
    show(alarm);
  }
  for (const alarms::Missed& missed : step.missed) {
    const milliseconds started = at.wall - at.boot;
    const Reason reason = missed.unanswered ? Reason::Unanswered
        : missed.at < started               ? Reason::Off
        : missed.at < before.wall           ? Reason::SignedOut
        : slept                             ? (m_canWake ? Reason::DidNotWake : Reason::Asleep)
                                            : Reason::Other;
    if (reason == Reason::DidNotWake) {
      setSleepsThrough(true);
    }
    static constexpr std::array kWhy{"nobody answered", "computer off",       "signed out",
                                     "asleep",          "it did not wake up", "shell not running"};
    kLog.info("alarm #{} missed: {}", missed.id, kWhy[static_cast<std::size_t>(reason)]);
    showMissed(missed, reason);
  }
  if (step.changed) {
    changed();
  } else {
    arm();
    // The wait alone brought the alarm close: the computer now stays awake for it, or wakes at another time.
    if (wake() != m_told) {
      notify();
    }
  }
  followRinging();
}

std::optional<milliseconds> AlarmService::checksIn() const {
  const auto next = m_alarms.nextChange();
  if (!next.has_value()) {
    return std::nullopt;
  }
  const milliseconds wall = now().wall;
  milliseconds wait = *next - wall;
  if (const auto ring = m_alarms.nextRing(); ring.has_value()) {
    // wakeTime() and needsAwake() change on the way there too.
    for (const milliseconds early : {kInAMoment, kWakeEarly}) {
      if (const milliseconds left = *ring - early - wall; left > 0ms) {
        wait = std::min(wait, left);
      }
    }
  }
  return std::clamp(wait, milliseconds::zero(), kLongestWait);
}

void AlarmService::arm() {
  const auto wait = checksIn();
  if (!wait.has_value()) {
    m_next.stop();
    return;
  }
  // The timer may fire a little early; a few milliseconds more save the second look.
  m_next.start(*wait + 5ms, [this] { check(); });
}

void AlarmService::save() {
  if (!m_config.setStateString(kOwner, kSaved, m_alarms.store(now()))) {
    kLog.warn("the alarms were not saved; a restart loses the change");
  }
}

void AlarmService::changed() {
  save();
  arm();
  notify();
}

void AlarmService::notify() {
  m_told = wake();
  for (const auto& callback : m_changed) {
    callback();
  }
}

void AlarmService::setCanWake(bool can) {
  if (std::exchange(m_canWake, can) != can) {
    notify();
  }
}

void AlarmService::setSleepsThrough(bool sleepsThrough) {
  if (std::exchange(m_sleepsThrough, sleepsThrough) != sleepsThrough) {
    kLog.info("this computer {} for an alarm", sleepsThrough ? "did not wake up" : "woke up");
    (void)m_config.setStateString(kOwner, kSleepsThrough, sleepsThrough ? "yes" : "no");
    notify();
  }
}

std::optional<std::uint32_t> AlarmService::add(alarms::Settings settings) {
  const Clock at = m_hooks.clock();
  if (!m_hasChecked) {
    m_checked = at;
    m_hasChecked = true;
  }
  const auto id = m_alarms.add(std::move(settings), {.wall = at.wall, .zone = at.zone});
  if (id.has_value()) {
    changed();
  }
  return id;
}

bool AlarmService::change(std::uint32_t id, alarms::Settings settings) {
  if (!m_alarms.change(id, std::move(settings), now())) {
    return false;
  }
  if (m_alarms.find(id)->state != alarms::State::Ringing) {
    hide(id);
  }
  followRinging();
  changed();
  return true;
}

bool AlarmService::remove(std::uint32_t id) {
  if (!m_alarms.remove(id)) {
    return false;
  }
  hide(id);
  followRinging();
  changed();
  return true;
}

bool AlarmService::stop(std::uint32_t id) {
  if (!m_alarms.stop(id)) {
    return false;
  }
  hide(id);
  followRinging();
  changed();
  return true;
}

bool AlarmService::snooze(std::uint32_t id) {
  if (!m_alarms.snooze(id, now())) {
    return false;
  }
  hide(id);
  followRinging();
  changed();
  return true;
}

bool AlarmService::tryOut(const std::string& sound) const {
  if (!m_hooks.ring || !std::ranges::contains(alarms::kSounds, sound, &alarms::Sound::id)) {
    return false;
  }
  m_hooks.ring(std::string(eventOf(sound)), 1.0F);
  return true;
}

std::vector<alarms::Alarm> AlarmService::ringing() const {
  std::vector<alarms::Alarm> out = m_alarms.sorted();
  std::erase_if(out, [](const alarms::Alarm& alarm) { return alarm.state != alarms::State::Ringing; });
  // The newest one leads.
  std::ranges::stable_sort(out, std::ranges::greater{}, &alarms::Alarm::since);
  return out;
}

bool AlarmService::keepsAwake() const {
  return m_alarms.has(alarms::State::Ringing) || m_alarms.has(alarms::State::Snoozed);
}

bool AlarmService::needsAwake() const {
  const auto next = m_alarms.nextRing();
  return m_alarms.has(alarms::State::Ringing) || (next.has_value() && *next - now().wall <= kInAMoment);
}

std::optional<milliseconds> AlarmService::wakeTime() const {
  const auto next = m_alarms.nextRing();
  if (!next.has_value()) {
    return std::nullopt;
  }
  return *next - now().wall > kWakeEarly ? *next - kWakeEarly : *next;
}

std::string AlarmService::timeText(milliseconds at) const {
  return formatLocalUnixTime(unixSeconds(at), localeSettings(m_config.config()).timeFormat);
}

void AlarmService::show(const alarms::Alarm& alarm) {
  std::vector<NoticeButton> buttons{
      {std::string(kStop), i18n::tr("alarm.stop"),
       [this, alarmId = alarm.id](std::uint32_t, const std::string&) { (void)stop(alarmId); }},
  };
  if (alarm.snooze > 0) {
    buttons.push_back(
        {std::string(kSnooze), i18n::tr("alarm.snooze", "count", alarm.snooze),
         [this, alarmId = alarm.id](std::uint32_t, const std::string&) { (void)snooze(alarmId); }}
    );
  }
  hide(alarm.id);
  const std::uint32_t id = m_notifications.addInternal(
      {.appName = i18n::tr("alarm.title"),
       .summary = alarm.name.empty() ? i18n::tr("alarm.title") : alarm.name,
       .body = timeText(alarm.rings),
       .target = NoticeTarget::App{"dev.andromeda.Time"},
       .buttons = std::move(buttons),
       .timeout = 0,
       // The user set it for this moment, so it shows in a Focus and over a full screen window.
       .dndPolicy = NotificationDndPolicy::Bypass,
       // In the notification center too, so one the pop-up left (another came over it) can still be answered.
       .persistInHistory = true,
       .suppressSound = true,
       .icon = "andromeda-glyph:alarm",
       .category = std::string(kAlarmCategory)}
  );
  if (id != 0) {
    m_shown[alarm.id] = id;
  }
}

void AlarmService::showMissed(const alarms::Missed& missed, Reason reason) {
  const char* why = "alarm.missed.other";
  switch (reason) {
  case Reason::Unanswered:
    why = "alarm.missed.unanswered";
    break;
  case Reason::Off:
    why = "alarm.missed.off";
    break;
  case Reason::SignedOut:
    why = "alarm.missed.signed-out";
    break;
  case Reason::Asleep:
    why = "alarm.missed.asleep";
    break;
  case Reason::DidNotWake:
    why = "alarm.missed.did-not-wake";
    break;
  case Reason::Other:
    break;
  }
  (void)m_notifications.addInternal(
      {.appName = i18n::tr("alarm.title"),
       .summary = missed.name.empty()
           ? i18n::tr("alarm.missed.title", "time", timeText(missed.at))
           : i18n::tr("alarm.missed.title-named", "name", missed.name, "time", timeText(missed.at)),
       .body = i18n::tr(why),
       .target = NoticeTarget::App{"dev.andromeda.Time"},
       .persistInHistory = true,
       .suppressSound = true,
       .icon = "andromeda-glyph:alarm-off"}
  );
}

void AlarmService::hide(std::uint32_t id) {
  if (const auto shown = m_shown.extract(id); !shown.empty()) {
    // Deferred: the answer may come from inside the notification's own action or close.
    DeferredCall::callLaterIfAlive(m_alive, [this, notification = shown.mapped()] {
      (void)m_notifications.close(notification);
      m_notifications.removeHistoryEntry(notification);
    });
  }
}

void AlarmService::followRinging() {
  if (!m_alarms.has(alarms::State::Ringing)) {
    m_ringAgain.stop();
  } else if (!m_ringAgain.active() && m_hooks.ring) {
    ring();
    m_ringAgain.startRepeating(kRingEvery, [this] { ring(); });
  }
}

void AlarmService::ring() {
  const auto loud = ringing();
  if (loud.empty()) {
    return;
  }
  const milliseconds at = now().wall;
  float gain = 0.0F;
  for (const alarms::Alarm& alarm : loud) {
    // A new round starts quiet again, but not after the user let it ring: each one is louder from the start.
    gain = std::max(gain, alarms::loudness(alarm, at - alarm.since + alarm.selfSnoozes * alarms::kGetLouderFor));
  }
  m_hooks.ring(std::string(eventOf(loud.front().sound)), gain);
}

nlohmann::json AlarmService::json() const {
  auto out = nlohmann::json::array();
  for (const alarms::Alarm& alarm : m_alarms.sorted()) {
    nlohmann::json entry{
        {"id", alarm.id},
        {"name", alarm.name},
        {"time", alarms::clockText(alarm.minute)},
        {"days", alarms::dayWords(alarm.days)},
        {"on", alarm.on},
        {"snooze", alarm.snooze},
        {"louder", alarm.louder},
        {"sound", alarm.sound},
        {"state",
         alarm.state == alarms::State::Ringing       ? "ringing"
             : alarm.state == alarms::State::Snoozed ? "snoozed"
                                                     : "waiting"},
    };
    if (alarm.next > 0ms) {
      entry["next"] = unixSeconds(alarm.next);
    }
    if (alarm.state == alarms::State::Snoozed) {
      entry["until"] = unixSeconds(alarm.since);
    }
    out.push_back(std::move(entry));
  }
  return out;
}

alarms::Settings AlarmService::settingsFrom(const nlohmann::json& fields, alarms::Settings settings) {
  if (!fields.is_object()) {
    throw std::invalid_argument("not a JSON object");
  }
  try {
    settings.name = fields.value("name", settings.name);
    settings.on = fields.value("on", settings.on);
    settings.snooze = fields.value("snooze", settings.snooze);
    settings.louder = fields.value("louder", settings.louder);
    settings.sound = fields.value("sound", settings.sound);
    if (const auto it = fields.find("time"); it != fields.end()) {
      const auto time = alarms::typed(it->get<std::string>());
      if (!time.has_value()) {
        throw std::invalid_argument(std::format("not a time: {}", it->get<std::string>()));
      }
      settings.minute = time->minute;
    }
    if (const auto it = fields.find("days"); it != fields.end()) {
      settings.days = 0;
      for (const auto& word : it->get<std::vector<std::string>>()) {
        const auto day = alarms::dayBits(word);
        if (!day.has_value()) {
          throw std::invalid_argument(std::format("not a day: {}", word));
        }
        settings.days |= *day;
      }
    }
  } catch (const nlohmann::json::exception& error) {
    throw std::invalid_argument(error.what());
  }
  return settings;
}

void AlarmService::registerIpc(IpcService& ipc) {
  namespace msg = noctalia::cli::msg;
  ipc.bind(msg::alarmSet, [this](const std::string& args) -> std::string {
    auto typed = alarms::typed(args);
    if (!typed.has_value()) {
      return "error: alarm-set requires a time such as 6:30 or 7am, then days such as mon-fri or daily, then a name\n";
    }
    const auto id = add(*std::move(typed));
    return id.has_value() ? std::format("{}\n", *id) : "error: there are too many alarms\n";
  });
  const auto withId = [](auto change) {
    return [change](const std::string& args) -> std::string {
      const auto id = parseId(StringUtils::trim(args));
      return id.has_value() && change(*id) ? "ok\n" : "error: no such alarm\n";
    };
  };
  const auto turn = [this](std::uint32_t id, bool on) {
    const alarms::Alarm* alarm = m_alarms.find(id);
    if (alarm == nullptr) {
      return false;
    }
    alarms::Settings settings = *alarm;
    settings.on = on;
    return change(id, std::move(settings));
  };
  ipc.bind(msg::alarmOn, withId([turn](std::uint32_t id) { return turn(id, true); }));
  ipc.bind(msg::alarmOff, withId([turn](std::uint32_t id) { return turn(id, false); }));
  ipc.bind(msg::alarmRemove, withId([this](std::uint32_t id) { return remove(id); }));
  ipc.bind(msg::alarmStop, withId([this](std::uint32_t id) { return stop(id); }));
  ipc.bind(msg::alarmSnooze, withId([this](std::uint32_t id) { return snooze(id); }));
  ipc.bind(msg::alarmStatus, [this](const std::string&) -> std::string { return jsonText(json()) + "\n"; });
}
