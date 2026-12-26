#include "time_data.h"

#include "app/state_store.h"
#include "core/log.h"
#include "core/sys/sys.h"
#include "dbus/session_bus.h"
#include "protocols/async_file_writer.h"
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

  local_seconds timeFrom(const std::string& text) {
    local_seconds time{};
    std::istringstream in{text};
    in >> std::chrono::parse(text.contains('T') ? "%FT%R" : "%F", time);
    if (in.fail()) {
      throw std::invalid_argument("not a time: " + text);
    }
    return time;
  }

  std::string timeText(local_seconds at, bool allDay) {
    return allDay ? std::format("{:%F}", std::chrono::floor<days>(at)) : std::format("{:%FT%R}", at);
  }

  std::int64_t instantOf(const std::string& text) { return instant({}, timeFrom(text)); }

  // How the calendars find it again.
  json nameOf(const TimeEvent& event) {
    json name{{"id", event.id}};
    if (event.occurrence.has_value()) {
      name["occurrence"] = *event.occurrence;
    }
    return name;
  }

  const char* scopeName(Scope scope) { return scope == Scope::This ? "this" : scope == Scope::Later ? "later" : "all"; }

  EventForm formOf(const json& event) {
    EventForm form{
        .title = event.value("title", ""),
        .location = event.value("location", ""),
        .notes = event.value("notes", ""),
        .allDay = event.value("all_day", false),
        .start = timeFrom(event.at("start")),
        .end = timeFrom(event.at("end")),
        .rule = event.value("rule", ""),
        .zone = event.value("time_zone", ""),
    };
    if (const auto it = event.find("reminder_minutes"); it != event.end() && !it->is_null()) {
      form.reminders = it->get<std::vector<int>>();
    }
    if (!form.allDay && !form.zone.empty()) {
      form.start = localTime({}, instant(form.zone, form.start));
      form.end = localTime({}, instant(form.zone, form.end));
    }
    return form;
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
      m_file("time", watcher), m_day(dayOf({}, clockNow())), m_from(m_day), m_to(m_day + kAhead), m_home(homeByZone()) {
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

void TimeData::look(local_days day, local_days from, local_days to) {
  if (day != m_day || from < m_from || to > m_to) {
    m_day = day;
    m_from = from;
    m_to = to;
    load();
  }
}

void TimeData::load() {
  ++m_loads;
  const local_days today = dayOf({}, clockNow());
  // From the day before: an event can run past midnight.
  const local_days from = std::min(today, m_from) - days{1};
  const local_days to = std::max(today + kAhead, m_to);
  ask("Calendars", {}, &TimeData::takeCalendars);
  ask("Day", {std::format("{:%F}", m_day)}, &TimeData::takeDay);
  // A Nepali month begins up to 32 days before the days that show, and ends as much after them.
  m_datesFrom = from - days{33};
  ask("Dates", {std::format("{:%F}", m_datesFrom), std::format("{:%F}", to + days{33})}, &TimeData::takeDates);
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
         .allDay = row.value("all_day", false),
         .editable = row.value("editable", false),
         .occurrence =
             row.contains("occurrence") ? std::optional(row.at("occurrence").get<std::int64_t>()) : std::nullopt}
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

void TimeData::takeDates(const std::string& text) {
  const json dates = json::parse(text);
  m_nepaliMonths = dates.at("months").get<std::vector<std::string>>();
  m_dates.clear();
  for (const json& day : dates.at("days")) {
    m_dates.push_back(
        day.is_array() ? std::optional(NepaliDay{.year = day.at(0), .month = day.at(1), .day = day.at(2)})
                       : std::nullopt
    );
  }
}

std::optional<NepaliDay> TimeData::nepali(local_days day) const {
  const auto at = (day - m_datesFrom).count();
  return at >= 0 && at < static_cast<std::int64_t>(m_dates.size()) ? m_dates[static_cast<std::size_t>(at)]
                                                                   : std::nullopt;
}

std::string TimeData::nepaliMonth(int month) const {
  return month >= 1 && month <= static_cast<int>(m_nepaliMonths.size())
      ? m_nepaliMonths[static_cast<std::size_t>(month - 1)]
      : std::string();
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
  add({.title = event.title, .allDay = event.allDay, .start = event.start, .end = event.end, .rule = event.rule}, {},
      std::move(done));
}

void TimeData::add(const EventForm& event, const std::string& folder, Done done) {
  json fields{
      {"title", event.title},
      {"start", timeText(event.start, event.allDay)},
      {"end", timeText(event.end, event.allDay)},
  };
  const auto say = [&](const char* name, const std::string& value) {
    if (!value.empty()) {
      fields[name] = value;
    }
  };
  say("location", event.location);
  say("notes", event.notes);
  say("rule", event.rule);
  say("folder", folder);
  if (event.reminders.has_value()) {
    fields["reminder_minutes"] = *event.reminders;
  }
  edit("Add", fields.dump(), std::move(done));
}

void TimeData::read(const TimeEvent& event, std::function<void(std::optional<EventForm> form)> done) {
  m_proxy->callMethodAsync("Read")
      .onInterface(kInterface)
      .withArguments(nameOf(event).dump())
      .uponReplyInvoke([done = std::move(done),
                        alive =
                            std::weak_ptr<int>(m_alive)](std::optional<sdbus::Error> error, const std::string& text) {
        if (alive.expired()) {
          return;
        }
        if (error.has_value()) {
          kLog.warn("Read: {}", error->getMessage());
          done(std::nullopt);
          return;
        }
        try {
          done(formOf(json::parse(text)));
        } catch (const std::exception& e) {
          kLog.warn("Read: {}", e.what());
          done(std::nullopt);
        }
      });
}

void TimeData::change(const TimeEvent& event, const EventForm& before, const EventForm& after, Scope scope, Done done) {
  json fields = nameOf(event);
  fields["scope"] = scopeName(scope);
  const auto say = [&](const char* name, const std::string& was, const std::string& now) {
    if (was != now) {
      fields[name] = now;
    }
  };
  say("title", before.title, after.title);
  say("location", before.location, after.location);
  say("notes", before.notes, after.notes);
  say("rule", before.rule, after.rule);
  if (before.reminders != after.reminders) {
    fields["reminder_minutes"] = after.reminders.has_value() ? json(*after.reminders) : json(nullptr);
  }
  if (before.start != after.start || before.end != after.end || before.allDay != after.allDay) {
    // On the event's own clock; one that begins or stops to be all day goes by this computer's.
    const bool own = !after.allDay && !before.allDay && !after.zone.empty();
    const auto there = [&](local_seconds at) { return own ? localTime(after.zone, instant({}, at)) : at; };
    fields["start"] = timeText(there(after.start), after.allDay);
    fields["end"] = timeText(there(after.end), after.allDay);
  }
  edit("Change", fields.dump(), std::move(done));
}

void TimeData::remove(const TimeEvent& event, Scope scope, Done done) {
  json fields = nameOf(event);
  fields["scope"] = scopeName(scope);
  edit("Remove", fields.dump(), std::move(done));
}

void TimeData::edit(const char* method, const std::string& fields, Done done) {
  m_proxy->callMethodAsync(method)
      .onInterface(kInterface)
      .withArguments(fields)
      .uponReplyInvoke([done = std::move(done),
                        alive = std::weak_ptr<int>(m_alive)](std::optional<sdbus::Error> error, const std::string&) {
        if (!alive.expired()) {
          done(error.has_value() ? error->getMessage() : std::string());
        }
      });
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
  m_changed();
  if (!m_leftOut) {
    m_file.write(write(m_home, m_cities));
    return;
  }
  // The file replaces what the user typed there: that is kept beside it first, or nothing is written.
  andromeda::writeFileAsync(
      m_file.path().string() + ".bad", m_file.text(), {},
      [this, kept = m_file.text(), alive = std::weak_ptr<int>(m_alive)](bool ok) {
        if (alive.expired()) {
          return;
        }
        if (!ok) {
          kLog.warn("time.toml is not written: its text cannot be kept as time.toml.bad");
          return;
        }
        if (m_file.text() == kept) {
          m_leftOut = false;
        }
        saveCities();
      }
  );
}

void TimeData::readCities() {
  City home = homeByZone();
  const Read got = read(m_file.text(), home, m_cities);
  if (got != Read::None) {
    m_home = std::move(home);
  }
  m_leftOut = got != Read::All;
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

TimeData::Read TimeData::read(const std::string& text, City& home, std::vector<City>& cities) {
  toml::table root;
  try {
    root = toml::parse(text);
  } catch (const toml::parse_error& e) {
    kLog.warn("time.toml: {}", e.description());
    return Read::None;
  }
  cities.clear();
  Read got = Read::All;
  const auto hours = [](const toml::table& table, City& city) {
    city.wakes = minutesOf(table["wakes"].value_or(std::string_view()), city.wakes);
    city.sleeps = minutesOf(table["sleeps"].value_or(std::string_view()), city.sleeps);
  };
  if (const toml::table* own = root["home"].as_table()) {
    hours(*own, home);
  }
  const toml::array* list = root["city"].as_array();
  if (list == nullptr && root.contains("city")) {
    got = Read::Part;
  }
  if (list != nullptr) {
    for (const toml::node& node : *list) {
      const toml::table* table = node.as_table();
      if (table == nullptr) {
        got = Read::Part;
        continue;
      }
      City city{
          .zone = (*table)["zone"].value_or(std::string()),
          .name = (*table)["name"].value_or(std::string()),
          .who = (*table)["who"].value_or(std::string())
      };
      if (city.zone.empty() || !sys::zoneAt(city.zone, clockNow()).has_value()) {
        kLog.warn("time.toml: no time zone \"{}\"", city.zone);
        got = Read::Part;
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
  return got;
}
