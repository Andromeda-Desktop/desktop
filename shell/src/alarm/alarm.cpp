#include "alarm/alarm.h"

#include "core/log.h"
#include "util/string_utils.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <nlohmann/json.hpp>
#include <ranges>
#include <utility>

namespace {

  using namespace std::chrono_literals;
  using alarms::Alarm;
  using alarms::milliseconds;
  using alarms::State;
  using std::chrono::days;
  using std::chrono::floor;
  using std::chrono::local_days;
  using std::chrono::local_seconds;
  using std::chrono::minutes;
  using std::chrono::seconds;
  using std::chrono::sys_seconds;

  constexpr Logger kLog("alarm");

  constexpr std::array<std::string_view, 7> kDays{"sunday",   "monday", "tuesday", "wednesday",
                                                  "thursday", "friday", "saturday"};

  // How far a clock may be put back before an alarm that rang already rings again.
  constexpr milliseconds kPutBack = 1h;

  local_seconds localTime(milliseconds at, const std::chrono::time_zone* zone) {
    const sys_seconds when{floor<seconds>(at)};
    return zone != nullptr ? zone->to_local(when) : local_seconds{when.time_since_epoch()};
  }

  milliseconds instant(local_seconds local, const std::chrono::time_zone* zone) {
    return zone != nullptr ? milliseconds{zone->to_sys(local, std::chrono::choose::earliest).time_since_epoch()}
                           : milliseconds{local.time_since_epoch()};
  }

  // Cuts `name` at a whole UTF-8 character.
  std::string shortName(std::string_view name) {
    std::string out(StringUtils::trim(name));
    std::ranges::replace_if(out, [](unsigned char c) { return c < 0x20 || c == 0x7f; }, ' ');
    std::size_t characters = 0;
    for (std::size_t i = 0; i < out.size(); ++i) {
      if ((static_cast<unsigned char>(out[i]) & 0xC0U) != 0x80U && characters++ == alarms::kLongestName) {
        out.resize(i);
        break;
      }
    }
    return out;
  }

  bool makesSense(const alarms::Settings& settings) {
    return settings.minute >= 0
        && settings.minute < 24 * 60
        && settings.days <= alarms::kEveryDay
        && settings.snooze >= 0
        && settings.snooze <= alarms::kLongestSnooze
        && std::ranges::contains(alarms::kSounds, settings.sound, &alarms::Sound::id);
  }

  // The next time after `now`. One that rang just now does not ring again when the clock is put back a little.
  milliseconds nextOf(const Alarm& alarm, const alarms::Now& now) {
    const bool putBack = alarm.last > now.wall && alarm.last - now.wall < kPutBack;
    return alarms::occurrence(alarm, putBack ? alarm.last : now.wall, now.zone);
  }

  void quiet(Alarm& alarm) {
    alarm.state = State::Waiting;
    alarm.rings = {};
    alarm.since = {};
    alarm.selfSnoozes = 0;
    if (alarm.days == 0 && alarm.next == 0ms) {
      alarm.on = false; // it was for one time, and that is over
    }
  }

  void ringNow(Alarm& alarm, milliseconds at) {
    alarm.state = State::Ringing;
    alarm.since = at;
  }

} // namespace

namespace alarms {

  milliseconds occurrence(const Settings& settings, milliseconds after, const std::chrono::time_zone* zone) {
    const auto today = floor<days>(localTime(after, zone));
    // From the day before: a clock change at midnight can put a time of that day after `after`.
    for (local_days day = today - days{1}; day <= today + days{8}; day += days{1}) {
      const unsigned weekday = std::chrono::weekday{day}.c_encoding();
      if (settings.days != 0 && ((settings.days >> weekday) & 1U) == 0) {
        continue;
      }
      if (const milliseconds at = instant(day + minutes{settings.minute}, zone); at > after) {
        return at;
      }
    }
    return after + days{1}; // not reached: a week holds every day
  }

  float loudness(const Settings& settings, milliseconds ringing) {
    if (!settings.louder) {
      return 1.0F;
    }
    const float part = std::clamp(
        static_cast<float>(ringing.count()) / static_cast<float>(milliseconds{kGetLouderFor}.count()), 0.0F, 1.0F
    );
    // The ear hears steps of the logarithm: from -30 dB up to full.
    return std::pow(10.0F, 1.5F * (part - 1.0F));
  }

  Alarm* List::alarm(std::uint32_t id) {
    const auto it = std::ranges::find(m_alarms, id, &Alarm::id);
    return it == m_alarms.end() ? nullptr : &*it;
  }

  const Alarm* List::find(std::uint32_t id) const {
    const auto it = std::ranges::find(m_alarms, id, &Alarm::id);
    return it == m_alarms.end() ? nullptr : &*it;
  }

  bool List::has(State state) const { return std::ranges::contains(m_alarms, state, &Alarm::state); }

  std::optional<std::uint32_t> List::add(Settings settings, const Now& now) {
    settings.name = shortName(settings.name);
    if (!makesSense(settings) || m_alarms.size() >= kMost) {
      return std::nullopt;
    }
    Alarm made{std::move(settings)};
    made.id = m_nextId++;
    if (made.on) {
      made.next = nextOf(made, now);
    }
    m_alarms.push_back(std::move(made));
    return m_alarms.back().id;
  }

  bool List::change(std::uint32_t id, Settings settings, const Now& now) {
    settings.name = shortName(settings.name);
    Alarm* changed = alarm(id);
    if (changed == nullptr || !makesSense(settings)) {
      return false;
    }
    const bool moved =
        settings.minute != changed->minute || settings.days != changed->days || settings.on != changed->on;
    static_cast<Settings&>(*changed) = std::move(settings);
    if (moved) {
      // Another time is another alarm: what rang is answered.
      changed->state = State::Waiting;
      changed->rings = {};
      changed->since = {};
      changed->selfSnoozes = 0;
      changed->last = {};
      changed->next = changed->on ? nextOf(*changed, now) : 0ms;
    }
    return true;
  }

  bool List::remove(std::uint32_t id) {
    return std::erase_if(m_alarms, [id](const Alarm& alarm) { return alarm.id == id; }) > 0;
  }

  bool List::stop(std::uint32_t id) {
    Alarm* answered = alarm(id);
    if (answered == nullptr || answered->state == State::Waiting) {
      return false;
    }
    quiet(*answered);
    return true;
  }

  bool List::snooze(std::uint32_t id, const Now& now) {
    Alarm* answered = alarm(id);
    if (answered == nullptr || answered->state != State::Ringing || answered->snooze == 0) {
      return false;
    }
    answered->state = State::Snoozed;
    answered->since = now.wall + minutes{answered->snooze};
    answered->selfSnoozes = 0; // somebody is there
    return true;
  }

  Step List::advance(const Now& now) {
    Step step;
    for (Alarm& alarm : m_alarms) {
      if (alarm.state == State::Snoozed) {
        // The clock was put back: the snooze is no longer than it was set for.
        if (const milliseconds longest = now.wall + minutes{alarm.snooze}; alarm.since > longest) {
          alarm.since = longest;
          step.changed = true;
        }
        if (alarm.since <= now.wall) {
          step.changed = true;
          if (now.wall - alarm.since <= kLate) {
            ringNow(alarm, now.wall);
            step.rang.push_back(alarm.id);
          } else {
            step.missed.push_back({.id = alarm.id, .name = alarm.name, .at = alarm.rings});
            quiet(alarm);
          }
        }
      } else if (alarm.state == State::Ringing) {
        const milliseconds rung = now.wall - alarm.since;
        if (rung < 0ms) {
          alarm.since = now.wall;
          step.changed = true;
        } else if (rung >= kRingFor) {
          step.changed = true;
          step.quiet.push_back(alarm.id);
          if (alarm.snooze > 0 && alarm.selfSnoozes < kSelfSnoozes && rung <= kRingFor + kLate) {
            ++alarm.selfSnoozes;
            alarm.state = State::Snoozed;
            alarm.since = now.wall + minutes{alarm.snooze};
          } else {
            step.missed.push_back(
                {.id = alarm.id, .name = alarm.name, .at = alarm.rings, .unanswered = rung <= kRingFor + kLate}
            );
            quiet(alarm);
          }
        }
      }
      if (!alarm.on || alarm.next == 0ms) {
        continue;
      }
      if (alarm.next > now.wall) {
        // Another time zone or a set clock moves an alarm that waits.
        if (const milliseconds next = nextOf(alarm, now); next != alarm.next) {
          alarm.next = next;
          step.changed = true;
        }
        continue;
      }
      // Of several that passed (the computer was off for days) only the last one counts.
      milliseconds due = alarm.next;
      if (alarm.days != 0) {
        due = std::max(due, now.wall - days{8});
        for (milliseconds next = due; next <= now.wall; next = occurrence(alarm, next, now.zone)) {
          due = next;
        }
      }
      step.changed = true;
      alarm.last = due;
      alarm.next = alarm.days != 0 ? nextOf(alarm, now) : 0ms;
      if (now.wall - due <= kLate) {
        alarm.rings = due;
        alarm.selfSnoozes = 0;
        ringNow(alarm, now.wall);
        std::erase(step.rang, alarm.id);
        step.rang.push_back(alarm.id);
      } else {
        step.missed.push_back({.id = alarm.id, .name = alarm.name, .at = due});
        if (alarm.state == State::Waiting) {
          quiet(alarm);
        }
      }
    }
    return step;
  }

  std::optional<milliseconds> List::nextChange() const {
    std::optional<milliseconds> next;
    const auto consider = [&next](milliseconds at) { next = next.has_value() ? std::min(*next, at) : at; };
    for (const Alarm& alarm : m_alarms) {
      if (alarm.on && alarm.next > 0ms) {
        consider(alarm.next);
      }
      if (alarm.state == State::Snoozed) {
        consider(alarm.since);
      } else if (alarm.state == State::Ringing) {
        consider(alarm.since + kRingFor);
      }
    }
    return next;
  }

  std::optional<milliseconds> List::nextRing() const {
    std::optional<milliseconds> next;
    for (const Alarm& alarm : m_alarms) {
      const milliseconds at = alarm.state == State::Snoozed ? alarm.since : alarm.on ? alarm.next : 0ms;
      if (at > 0ms) {
        next = next.has_value() ? std::min(*next, at) : at;
      }
    }
    return next;
  }

  std::vector<Alarm> List::sorted() const {
    std::vector<Alarm> out = m_alarms;
    std::ranges::stable_sort(out, {}, &Alarm::minute);
    return out;
  }

  std::string List::store(const Now& now) const {
    if (m_alarms.empty()) {
      return {};
    }
    auto entries = nlohmann::json::array();
    for (const Alarm& alarm : m_alarms) {
      nlohmann::json entry{{"id", alarm.id},       {"minute", alarm.minute},     {"days", alarm.days},
                           {"on", alarm.on},       {"snooze", alarm.snooze},     {"louder", alarm.louder},
                           {"sound", alarm.sound}, {"next", alarm.next.count()}, {"last", alarm.last.count()}};
      if (!alarm.name.empty()) {
        entry["name"] = alarm.name;
      }
      if (alarm.state != State::Waiting) {
        entry["state"] = alarm.state == State::Ringing ? "ringing" : "snoozed";
        entry["rings"] = alarm.rings.count();
        entry["since"] = alarm.since.count();
        entry["self_snoozes"] = alarm.selfSnoozes;
      }
      entries.push_back(std::move(entry));
    }
    return nlohmann::json{
        {"saved", now.wall.count()}, {"next_id", m_nextId}, {"alarms", std::move(entries)}
    }.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
  }

  List List::restore(std::string_view stored) {
    List list;
    if (stored.empty()) {
      return list;
    }
    try {
      const auto root = nlohmann::json::parse(stored);
      const auto time = [](const nlohmann::json& entry, const char* key) {
        return milliseconds(std::max<std::int64_t>(entry.value(key, std::int64_t{0}), 0));
      };
      list.m_savedAt = time(root, "saved");
      list.m_nextId = root.value("next_id", 1U);
      for (const auto& entry : root.at("alarms")) try {
        const Settings usual;
        Alarm alarm{Settings{
            .name = shortName(entry.value("name", std::string{})),
            .minute = entry.at("minute").get<int>(),
            .days = entry.at("days").get<std::uint8_t>(),
            .on = entry.at("on").get<bool>(),
            .snooze = entry.value("snooze", usual.snooze),
            .louder = entry.value("louder", usual.louder),
            .sound = entry.value("sound", usual.sound),
        }};
        if (!std::ranges::contains(kSounds, alarm.sound, &Sound::id)) {
          alarm.sound = usual.sound; // a newer version's sound; the alarm still rings
        }
        alarm.id = entry.at("id").get<std::uint32_t>();
        alarm.next = alarm.on ? time(entry, "next") : 0ms;
        alarm.last = time(entry, "last");
        if (const auto state = entry.value("state", std::string{}); state == "ringing" || state == "snoozed") {
          alarm.state = state == "ringing" ? State::Ringing : State::Snoozed;
          alarm.rings = time(entry, "rings");
          alarm.since = time(entry, "since");
          alarm.selfSnoozes = entry.value("self_snoozes", 0);
        }
        if (makesSense(alarm) && list.m_alarms.size() < kMost && list.find(alarm.id) == nullptr) {
          list.m_nextId = std::max(list.m_nextId, alarm.id + 1);
          list.m_alarms.push_back(std::move(alarm));
        }
      } catch (const nlohmann::json::exception& error) {
        kLog.warn("one saved alarm is unreadable: {}", error.what()); // the others still ring
      }
    } catch (const nlohmann::json::exception& error) {
      kLog.warn("saved alarms are unreadable: {}", error.what());
      return {};
    }
    return list;
  }

  std::string clockText(int minute) { return std::format("{:02}:{:02}", minute / 60, minute % 60); }

  std::vector<std::string> dayWords(std::uint8_t bits) {
    std::vector<std::string> words;
    for (std::size_t day = 0; day < kDays.size(); ++day) {
      if (((bits >> day) & 1U) != 0) {
        words.emplace_back(kDays[day].substr(0, 3));
      }
    }
    return words;
  }

  std::optional<std::uint8_t> dayBits(std::string_view words) {
    const std::string text = StringUtils::toLower(std::string(words));
    if (text == "daily") {
      return kEveryDay;
    }
    const auto day = [](std::string_view word) -> std::optional<std::size_t> {
      const auto it = std::ranges::find_if(kDays, [word](std::string_view name) { return name.starts_with(word); });
      return word.size() < 3 || it == kDays.end() ? std::nullopt
                                                  : std::optional(static_cast<std::size_t>(it - kDays.begin()));
    };
    unsigned bits = 0;
    for (const auto& part : std::views::split(text, ',')) {
      const std::string_view piece(part);
      const std::size_t dash = piece.find('-');
      const auto first = day(piece.substr(0, dash));
      const auto last = dash == std::string_view::npos ? first : day(piece.substr(dash + 1));
      if (!first.has_value() || !last.has_value()) {
        return std::nullopt;
      }
      for (std::size_t at = *first;; at = (at + 1) % kDays.size()) { // "fri-mon" goes over the weekend
        bits |= 1U << at;
        if (at == *last) {
          break;
        }
      }
    }
    return static_cast<std::uint8_t>(bits);
  }

  std::optional<Settings> typed(std::string_view text) {
    std::vector<std::string_view> words;
    for (const auto& part : std::views::split(text, ' ')) {
      if (const std::string_view word(part); !word.empty()) {
        words.push_back(word);
      }
    }
    if (words.empty()) {
      return std::nullopt;
    }
    // "6:30", "06:30", "7", each with "am" or "pm" at its end or as the next word.
    std::string clock = StringUtils::toLower(std::string(words.front()));
    std::size_t used = 1;
    if (words.size() > 1) {
      if (const std::string next = StringUtils::toLower(std::string(words[1])); next == "am" || next == "pm") {
        clock += next;
        ++used;
      }
    }
    std::optional<bool> afternoon;
    if (clock.ends_with("am") || clock.ends_with("pm")) {
      afternoon = clock.ends_with("pm");
      clock.resize(clock.size() - 2);
    }
    const auto number = [](std::string_view digits, int most) -> std::optional<int> {
      if (digits.empty() || digits.size() > 2 || !std::ranges::all_of(digits, [](char c) {
            return c >= '0' && c <= '9';
          })) {
        return std::nullopt;
      }
      int value = 0;
      for (const char c : digits) {
        value = value * 10 + (c - '0');
      }
      return value <= most ? std::optional(value) : std::nullopt;
    };
    const std::string_view whole = clock;
    const std::size_t colon = whole.find(':');
    auto hour = number(whole.substr(0, colon), afternoon.has_value() ? 12 : 23);
    const auto minute = colon == std::string_view::npos ? std::optional(0) : number(whole.substr(colon + 1), 59);
    if (!hour.has_value()
        || !minute.has_value()
        || (afternoon.has_value() && *hour == 0)
        || (colon != std::string_view::npos && whole.size() - colon != 3)) {
      return std::nullopt;
    }
    if (afternoon.has_value()) {
      hour = *hour % 12 + (*afternoon ? 12 : 0);
    }
    Settings settings{.minute = *hour * 60 + *minute};
    if (words.size() > used) {
      if (const auto days = dayBits(words[used]); days.has_value()) {
        settings.days = *days;
        ++used;
      }
    }
    std::string name;
    for (const std::string_view word : words | std::views::drop(used)) {
      name.append(name.empty() ? "" : " ").append(word);
    }
    settings.name = shortName(name);
    return settings;
  }

} // namespace alarms
