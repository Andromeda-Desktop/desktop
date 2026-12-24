#include "time_data.h"

#include "app/state_store.h"
#include "core/log.h"
#include "core/sys/sys.h"
#include "dbus/session_bus.h"
#include "protocols/toml.h"
#include "quick_event.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <ctime>
#include <exception>
#include <format>
#include <nlohmann/json.hpp>
#include <sdbus-c++/sdbus-c++.h>
#include <set>
#include <sstream>
#include <string_view>
#include <utility>

namespace {

  using nlohmann::json;
  using namespace time_rules;
  using std::chrono::days;
  using std::chrono::local_days;
  using std::chrono::local_seconds;

  constexpr Logger kLog("time");
  const sdbus::ServiceName kService{"org.andromeda.Shell1"};
  const sdbus::ObjectPath kPath{"/org/andromeda/Calendar1"};
  constexpr auto kInterface = "org.andromeda.Calendar1";
  constexpr auto kAhead = days{15};

  std::int64_t clockNow() { return std::time(nullptr); }

  std::int64_t instantOf(const std::string& text) {
    local_seconds time{};
    std::istringstream in{text};
    in >> std::chrono::parse(text.contains('T') ? "%FT%R" : "%F", time);
    if (in.fail()) {
      throw std::invalid_argument("not a time: " + text);
    }
    return instant({}, time);
  }

  std::string lowered(std::string_view text) {
    std::string out(text);
    std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
  }

  // `word` stands in `text` with nothing but its own letters: "Lee" is not in
  // "sleep".
  bool holdsWord(const std::string& text, const std::string& word) {
    const auto letter = [&](std::size_t at) {
      return at < text.size()
          && (std::isalnum(static_cast<unsigned char>(text[at])) != 0 || static_cast<unsigned char>(text[at]) >= 0x80);
    };
    for (std::size_t at = text.find(word); !word.empty() && at != std::string::npos; at = text.find(word, at + 1)) {
      if ((at == 0 || !letter(at - 1)) && !letter(at + word.size())) {
        return true;
      }
    }
    return false;
  }

  std::string clockText(int minutes) { return std::format("{:02}:{:02}", minutes / 60, minutes % 60); }

  int minutesOf(std::string_view text, int fallback) {
    int hour = 0;
    int minute = 0;
    char colon = 0;
    std::istringstream in{std::string(text)};
    in >> hour >> colon >> minute;
    return !in.fail()
            && colon == ':'
            && hour >= 0
            && hour <= 24
            && minute >= 0
            && minute < 60
            && hour * 60 + minute <= 24 * 60
        ? hour * 60 + minute
        : fallback;
  }

  City homeByZone() {
    const std::string zone = localZone();
    std::string name = zone.substr(zone.rfind('/') + 1);
    std::ranges::replace(name, '_', ' ');
    return {.zone = {}, .name = std::move(name), .who = {}};
  }

} // namespace

TimeData::TimeData(SessionBus& bus, DirectoryWatcher& watcher, StateStore& state, std::function<void()> changed)
    : m_state(state), m_changed(std::move(changed)), m_proxy(sdbus::createProxy(bus.connection(), kService, kPath)),
      m_file("time", watcher), m_day(dayOf({}, clockNow())), m_home(homeByZone()) {
  readCities();
  m_fileChanged = m_file.changed().connect([this] {
    readCities();
    m_changed();
  });
  m_proxy->uponSignal("Changed").onInterface(kInterface).call([this] { load(); });
  m_owner = NameOwnerWatch::name(
      bus.connection(), kService,
      [this](const std::string& /*name*/, const std::string& /*old*/, const std::string& owner) {
        if (!owner.empty()) {
          load();
        } else {
          m_stock = Stock::Failed;
          m_changed();
        }
      }
  );
}

TimeData::~TimeData() = default;

void TimeData::look(local_days day) {
  if (day != m_day) {
    m_day = day;
    load();
  }
}

void TimeData::load() {
  ++m_loads;
  const local_days today = dayOf({}, clockNow());
  // From the day before: an event can run past midnight.
  const local_days from = std::min(today, m_day) - days{1};
  const local_days to = std::max(today, m_day) + kAhead;
  ask("Calendars", {}, &TimeData::takeCalendars);
  ask("Day", {std::format("{:%F}", m_day)}, &TimeData::takeDay);
  ask("Events", {std::format("{:%F}", from), std::format("{:%F}", to)}, &TimeData::takeEvents);
}

void TimeData::ask(
    const char* method, const std::vector<std::string>& arguments, void (TimeData::*take)(const std::string& text)
) {
  sdbus::MethodName name{method};
  auto message = m_proxy->createMethodCall(sdbus::InterfaceName{kInterface}, name);
  for (const std::string& argument : arguments) {
    message << argument;
  }
  try {
    m_proxy->callMethodAsync(
        message,
        [this, take, name, load = m_loads,
         alive = std::weak_ptr<int>(m_alive)](sdbus::MethodReply reply, std::optional<sdbus::Error> error) {
          if (alive.expired() || load != m_loads) {
            return;
          }
          try {
            if (error.has_value()) {
              throw std::runtime_error(error->getMessage());
            }
            std::string text;
            reply >> text;
            (this->*take)(text);
          } catch (const std::exception& e) {
            kLog.warn("{}: {}", std::string(name), e.what());
            if (take == &TimeData::takeEvents && m_stock != Stock::Ready) {
              m_stock = Stock::Failed;
            }
          }
          m_changed();
        }
    );
  } catch (const sdbus::Error& e) {
    kLog.warn("{}: {}", method, e.what());
  }
}

void TimeData::takeEvents(const std::string& text) {
  std::vector<TimeEvent> events;
  for (const json& row : json::parse(text)) {
    if (row.value("declined", false)) {
      continue;
    }
    events.push_back(
        {.id = row.value("id", ""),
         .title = row.value("title", ""),
         .calendar = row.value("calendar", ""),
         .location = row.value("location", ""),
         .url = row.value("url", ""),
         .span = {.from = instantOf(row.at("start")), .to = instantOf(row.at("end"))},
         .allDay = row.value("all_day", false)}
    );
  }
  std::ranges::stable_sort(events, [](const TimeEvent& a, const TimeEvent& b) {
    return a.span.from != b.span.from ? a.span.from < b.span.from : a.allDay && !b.allDay;
  });
  m_events = std::move(events);
  kLog.debug("{} events", m_events.size());
  m_stock = Stock::Ready;
  // Calendars of online accounts are known by their events.
  m_calendars = m_local;
  std::set<std::string> names;
  for (const TimeCalendar& calendar : m_calendars) {
    names.insert(calendar.name);
  }
  std::set<std::string> online;
  for (const TimeEvent& event : m_events) {
    if (!event.calendar.empty() && !names.contains(event.calendar)) {
      online.insert(event.calendar);
    }
  }
  for (const std::string& name : online) {
    m_calendars.push_back({.name = name, .here = false, .folder = {}});
  }
}

void TimeData::takeCalendars(const std::string& text) {
  m_local.clear();
  for (const json& row : json::parse(text)) {
    m_local.push_back({.name = row.value("name", ""), .here = true, .folder = row.value("folder", "")});
  }
}

void TimeData::takeDay(const std::string& text) {
  const json day = json::parse(text);
  m_nepali = day.value("nepali", "");
  m_weather = day.value("weather", "");
}

std::vector<TimeEvent> TimeData::events(Span span) const {
  std::vector<TimeEvent> found;
  for (const TimeEvent& event : m_events) {
    if (event.span.from < span.to
        && (event.span.to > span.from || event.span.from >= span.from)
        && !hidden(event.calendar)) {
      found.push_back(event);
      found.back().quiet = sign(event.calendar) == "moon";
    }
  }
  std::ranges::stable_partition(found, &TimeEvent::allDay);
  return found;
}

void TimeData::add(const QuickEvent& event, Done done) {
  json fields{{"title", event.title}};
  const auto text = [&](local_seconds at) {
    return event.allDay ? std::format("{:%F}", std::chrono::floor<days>(at)) : std::format("{:%FT%R}", at);
  };
  fields["start"] = text(event.start);
  fields["end"] = text(event.end);
  if (!event.rule.empty()) {
    fields["rule"] = event.rule;
  }
  auto finish = [done = std::move(done),
                 alive = std::weak_ptr<int>(m_alive)](std::optional<sdbus::Error> error, const std::string&) {
    if (!alive.expired()) {
      done(error.has_value() ? error->getMessage() : std::string());
    }
  };
  m_proxy->callMethodAsync("Add")
      .onInterface(kInterface)
      .withArguments(fields.dump())
      .uponReplyInvoke(std::move(finish));
}

void TimeData::undo(Done done) {
  m_proxy->callMethodAsync("Undo")
      .onInterface(kInterface)
      .uponReplyInvoke([done = std::move(done),
                        alive = std::weak_ptr<int>(m_alive)](std::optional<sdbus::Error> error, const std::string&) {
        if (!alive.expired()) {
          done(error.has_value() ? error->getMessage() : std::string());
        }
      });
}

bool TimeData::hidden(const std::string& calendar) const {
  const auto hidden = m_state.get<std::vector<std::string>>("/calendars/hidden", {});
  return std::ranges::find(hidden, calendar) != hidden.end();
}

void TimeData::setHidden(const std::string& calendar, bool hide) {
  auto names = m_state.get<std::vector<std::string>>("/calendars/hidden", {});
  std::erase(names, calendar);
  if (hide) {
    names.push_back(calendar);
  }
  m_state.set("/calendars/hidden", names);
  m_changed();
}

std::string TimeData::guessSign(const std::string& calendar) {
  constexpr std::array<std::pair<const char*, const char*>, 22> kSigns{{
      {"holiday", "flag"},        {"work", "briefcase"}, {"office", "briefcase"}, {"business", "briefcase"},
      {"team", "briefcase"},      {"job", "briefcase"},  {"family", "home"},      {"home", "home"},
      {"birthday", "cake"},       {"school", "school"},  {"class", "school"},     {"course", "school"},
      {"study", "school"},        {"travel", "plane"},   {"trip", "plane"},       {"flight", "plane"},
      {"sport", "ball-football"}, {"gym", "barbell"},    {"fitness", "barbell"},  {"health", "heart"},
      {"focus", "moon"},          {"personal", "user"},
  }};
  const std::string name = lowered(calendar);
  for (const auto& [word, symbol] : kSigns) {
    if (name.contains(word)) {
      return symbol;
    }
  }
  return "calendar";
}

std::string TimeData::sign(const std::string& calendar) const {
  const auto signs = m_state.get<std::map<std::string, std::string>>("/calendars/signs", {});
  const auto own = signs.find(calendar);
  return own != signs.end() ? own->second : guessSign(calendar);
}

void TimeData::setSign(const std::string& calendar, const std::string& symbol) {
  auto signs = m_state.get<std::map<std::string, std::string>>("/calendars/signs", {});
  signs[calendar] = symbol;
  m_state.set("/calendars/signs", signs);
  m_changed();
}

void TimeData::setHome(const City& home) {
  m_home = home;
  saveCities();
}

void TimeData::setCities(std::vector<City> cities) {
  m_cities = std::move(cities);
  saveCities();
}

void TimeData::saveCities() {
  m_file.write(write(m_home, m_cities));
  m_changed();
}

void TimeData::readCities() {
  m_home = homeByZone();
  read(m_file.text(), m_home, m_cities);
}

std::vector<City> TimeData::everyone() const {
  std::vector<City> all{m_home};
  all.insert(all.end(), m_cities.begin(), m_cities.end());
  return all;
}

const City* TimeData::cityOf(const TimeEvent& event) const {
  const std::string text = lowered(event.title + " " + event.location);
  for (const City& city : m_cities) {
    if (holdsWord(text, lowered(city.name))) {
      return &city;
    }
    // "Sam and Lee", "Sam, Lee": each of them.
    std::istringstream names{lowered(city.who)};
    for (std::string name; names >> name;) {
      while (!name.empty() && std::ispunct(static_cast<unsigned char>(name.back())) != 0) {
        name.pop_back();
      }
      if (name.size() > 1 && name != "and" && holdsWord(text, name)) {
        return &city;
      }
    }
  }
  return nullptr;
}

std::string TimeData::write(const City& home, const std::vector<City>& cities) {
  const auto table = [](const City& city) {
    toml::table out;
    out.insert("name", city.name);
    if (!city.zone.empty()) {
      out.insert("zone", city.zone);
    }
    if (!city.who.empty()) {
      out.insert("who", city.who);
    }
    out.insert("wakes", clockText(city.wakes));
    out.insert("sleeps", clockText(city.sleeps));
    return out;
  };
  toml::table root;
  toml::table own = table(home);
  own.erase("name"); // follows this computer's time zone
  root.insert("home", std::move(own));
  toml::array list;
  for (const City& city : cities) {
    list.push_back(table(city));
  }
  root.insert("city", std::move(list));
  std::ostringstream out;
  out << root << "\n";
  return out.str();
}

void TimeData::read(const std::string& text, City& home, std::vector<City>& cities) {
  cities.clear();
  toml::table root;
  try {
    root = toml::parse(text);
  } catch (const toml::parse_error& e) {
    kLog.warn("time.toml: {}", e.description());
    return;
  }
  const auto hours = [](const toml::table& table, City& city) {
    city.wakes = minutesOf(table["wakes"].value_or(std::string_view()), city.wakes);
    city.sleeps = minutesOf(table["sleeps"].value_or(std::string_view()), city.sleeps);
  };
  if (const toml::table* own = root["home"].as_table()) {
    hours(*own, home);
  }
  if (const toml::array* list = root["city"].as_array()) {
    for (const toml::node& node : *list) {
      const toml::table* table = node.as_table();
      if (table == nullptr) {
        continue;
      }
      City city{
          .zone = (*table)["zone"].value_or(std::string()),
          .name = (*table)["name"].value_or(std::string()),
          .who = (*table)["who"].value_or(std::string())
      };
      if (city.zone.empty() || !sys::zoneAt(city.zone, clockNow()).has_value()) {
        kLog.warn("time.toml: no time zone \"{}\"", city.zone);
        continue;
      }
      if (city.name.empty()) {
        city.name = city.zone.substr(city.zone.rfind('/') + 1);
        std::ranges::replace(city.name, '_', ' ');
      }
      hours(*table, city);
      cities.push_back(std::move(city));
    }
  }
}
