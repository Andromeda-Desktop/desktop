#include "alarm_data.h"

#include "core/log.h"
#include "dbus/session_bus.h"
#include "time_rules.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <ctime>
#include <exception>
#include <format>
#include <nlohmann/json.hpp>
#include <sdbus-c++/sdbus-c++.h>
#include <stdexcept>
#include <utility>

namespace {

  using nlohmann::json;

  constexpr Logger kLog("time");
  const sdbus::ServiceName kService{"org.andromeda.Shell1"};
  const sdbus::ObjectPath kPath{"/org/andromeda/Alarms1"};
  constexpr auto kInterface = "org.andromeda.Alarms1";
  constexpr std::array kDays{"sun", "mon", "tue", "wed", "thu", "fri", "sat"};

  int minuteOf(const std::string& text) {
    int hour = 0;
    int minute = 0;
    if (std::sscanf(text.c_str(), "%2d:%2d", &hour, &minute) != 2) {
      throw std::invalid_argument("not a time: " + text);
    }
    return hour * 60 + minute;
  }

} // namespace

AlarmData::AlarmData(SessionBus& bus, std::function<void()> changed)
    : m_changed(std::move(changed)), m_proxy(sdbus::createProxy(bus.connection(), kService, kPath)) {
  m_proxy->uponSignal("Changed").onInterface(kInterface).call([this] { load(); });
  m_owner = NameOwnerWatch::name(
      bus.connection(), kService,
      [this](const std::string& /*name*/, const std::string& /*old*/, const std::string& owner) {
        if (!owner.empty()) {
          load();
        } else {
          ++m_loads;
          m_stock = Stock::Failed;
          m_alarms.clear();
          m_changed();
        }
      }
  );
}

AlarmData::~AlarmData() = default;

void AlarmData::loadWakes() {
  m_proxy->callMethodAsync("Wakes")
      .onInterface(kInterface)
      .uponReplyInvoke([this, alive = std::weak_ptr<int>(m_alive)](std::optional<sdbus::Error> error, bool wakes) {
        // A shell from before this method: they do not.
        const bool now = !error.has_value() && wakes;
        if (!alive.expired() && std::exchange(m_wakes, now) != now) {
          m_changed();
        }
      });
}

void AlarmData::load() {
  loadWakes();
  m_proxy->callMethodAsync("List")
      .onInterface(kInterface)
      .uponReplyInvoke([this, load = ++m_loads,
                        alive =
                            std::weak_ptr<int>(m_alive)](std::optional<sdbus::Error> error, const std::string& text) {
        if (alive.expired() || load != m_loads) {
          return;
        }
        try {
          if (error.has_value()) {
            throw std::runtime_error(error->getMessage());
          }
          m_alarms = read(text);
          m_stock = Stock::Ready;
          kLog.debug("{} alarms", m_alarms.size());
        } catch (const std::exception& e) {
          kLog.warn("alarms: {}", e.what());
          m_stock = Stock::Failed;
          m_alarms.clear();
        }
        m_changed();
      });
}

std::vector<TimeAlarm> AlarmData::read(const std::string& text) {
  std::vector<TimeAlarm> alarms;
  for (const json& entry : json::parse(text)) {
    TimeAlarm alarm;
    alarm.id = entry.at("id");
    alarm.name = entry.value("name", "");
    alarm.minute = minuteOf(entry.at("time"));
    for (const std::string& word : entry.at("days").get<std::vector<std::string>>()) {
      if (const auto it = std::ranges::find(kDays, word); it != kDays.end()) {
        alarm.days = static_cast<std::uint8_t>(alarm.days | 1U << (it - kDays.begin()));
      }
    }
    alarm.on = entry.value("on", true);
    alarm.snooze = entry.value("snooze", 0);
    alarm.louder = entry.value("louder", false);
    alarm.sound = entry.value("sound", alarm.sound);
    const std::string state = entry.value("state", "");
    alarm.state = state == "ringing" ? TimeAlarm::State::Ringing
        : state == "snoozed"         ? TimeAlarm::State::Snoozed
                                     : TimeAlarm::State::Waiting;
    alarm.next = entry.value("next", std::int64_t{0});
    alarm.until = entry.value("until", std::int64_t{0});
    alarms.push_back(std::move(alarm));
  }
  return alarms;
}

const TimeAlarm* AlarmData::find(std::uint32_t id) const {
  const auto it = std::ranges::find(m_alarms, id, &TimeAlarm::id);
  return it != m_alarms.end() ? &*it : nullptr;
}

const TimeAlarm* AlarmData::first() const {
  const TimeAlarm* first = nullptr;
  const auto rank = [](const TimeAlarm& alarm) {
    using State = TimeAlarm::State;
    return std::pair{
        alarm.state == State::Ringing       ? 0
            : alarm.state == State::Snoozed ? 1
                                            : 2,
        alarm.state == State::Snoozed ? alarm.until : alarm.next
    };
  };
  for (const TimeAlarm& alarm : m_alarms) {
    if ((alarm.next != 0 || alarm.state != TimeAlarm::State::Waiting)
        && (first == nullptr || rank(alarm) < rank(*first))) {
      first = &alarm;
    }
  }
  return first;
}

void AlarmData::add(const AlarmForm& alarm, Done done) { set(std::nullopt, alarm, std::move(done)); }

void AlarmData::change(std::uint32_t id, const AlarmForm& alarm, Done done) { set(id, alarm, std::move(done)); }

void AlarmData::set(std::optional<std::uint32_t> id, const AlarmForm& alarm, Done done) {
  auto days = json::array();
  for (std::size_t i = 0; i < kDays.size(); ++i) {
    if ((alarm.days >> i & 1U) != 0) {
      days.push_back(kDays[i]);
    }
  }
  json fields{
      {"name", alarm.name},     {"time", std::format("{:02}:{:02}", alarm.minute / 60, alarm.minute % 60)},
      {"days", days},           {"on", alarm.on},
      {"snooze", alarm.snooze}, {"louder", alarm.louder},
      {"sound", alarm.sound},
  };
  if (id.has_value()) {
    fields["id"] = *id;
  }
  m_proxy->callMethodAsync("Set")
      .onInterface(kInterface)
      .withArguments(fields.dump())
      .uponReplyInvoke([done = std::move(done),
                        alive = std::weak_ptr<int>(m_alive)](std::optional<sdbus::Error> error, std::uint32_t made) {
        if (!alive.expired()) {
          done(error.has_value() ? error->getMessage() : std::string(), made);
        }
      });
}

void AlarmData::call(const char* method, std::uint32_t id, Done done) {
  m_proxy->callMethodAsync(method)
      .onInterface(kInterface)
      .withArguments(id)
      .uponReplyInvoke([id, done = std::move(done),
                        alive = std::weak_ptr<int>(m_alive)](std::optional<sdbus::Error> error) {
        if (!alive.expired()) {
          done(error.has_value() ? error->getMessage() : std::string(), id);
        }
      });
}

void AlarmData::remove(std::uint32_t id, Done done) { call("Remove", id, std::move(done)); }

void AlarmData::stop(std::uint32_t id, Done done) { call("Stop", id, std::move(done)); }

void AlarmData::play(const std::string& sound) {
  m_proxy->callMethodAsync("Play")
      .onInterface(kInterface)
      .withArguments(sound)
      .uponReplyInvoke([](std::optional<sdbus::Error> error) {
        if (error.has_value()) {
          kLog.warn("play a sound: {}", error->getMessage());
        }
      });
}

std::int64_t AlarmData::nextRing(int minute, std::uint8_t days, std::int64_t now) {
  using std::chrono::local_days;
  const local_days today = time_rules::dayOf({}, now);
  for (int i = 0;; ++i) {
    const local_days day = today + std::chrono::days{i};
    const bool rings = days == 0 || (days >> std::chrono::weekday{day}.c_encoding() & 1U) != 0;
    const std::int64_t at = time_rules::instant({}, day + std::chrono::minutes{minute});
    if ((rings && at > now) || i == 8) {
      return at;
    }
  }
}
