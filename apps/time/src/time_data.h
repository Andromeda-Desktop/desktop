#pragma once

#include "app/config_file.h"
#include "core/signal.h"
#include "dbus/name_owner_watch.h"
#include "time_rules.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class DirectoryWatcher;
class SessionBus;
class StateStore;
struct QuickEvent;
namespace sdbus {
  class IProxy;
}

// An event as the pages show it, on this computer's clock.
struct TimeEvent {
  std::string id;
  std::string title;
  std::string calendar;
  std::string location;
  std::string url; // of the call or the place; empty: none
  time_rules::Span span;
  bool allDay = false;
  bool quiet = false;                     // time kept free for oneself: its calendar has the moon
  bool editable = false;                  // in a calendar on this computer
  std::optional<std::int64_t> occurrence; // one of a series: which

  [[nodiscard]] bool same(const TimeEvent& other) const { return id == other.id && occurrence == other.occurrence; }
};

// What a form sets on an event, on this computer's clock.
struct EventForm {
  std::string title;
  std::string location;
  std::string notes;
  bool allDay = false;
  std::chrono::local_seconds start;
  std::chrono::local_seconds end; // all-day: midnight after the last day
  std::string rule;               // an RRULE; empty: once
  // Minutes before it; empty: none, nullopt: the usual one of the user.
  std::optional<std::vector<int>> reminders;
  std::string zone; // the event's own; "": the same time on every clock

  bool operator==(const EventForm&) const = default;
};

// Which events of a series an edit is for.
enum class Scope : std::uint8_t { This, Later, All };

struct NepaliDay {
  int year = 0;
  int month = 0; // 1 is Baisakh
  int day = 0;
  bool operator==(const NepaliDay&) const = default;
};

struct TimeCalendar {
  std::string name;
  bool here = false; // on this computer, so events can be added to it
  std::string folder;
};

// What the app shows: the shell's calendars over org.andromeda.Calendar1, and
// the cities in time.toml.
class TimeData {
public:
  enum class Stock : std::uint8_t { Loading, Ready, Failed };

  // `changed` runs after anything here is not what it was, also after another
  // app or the user's editor changed it.
  TimeData(SessionBus& bus, DirectoryWatcher& watcher, StateStore& state, std::function<void()> changed);
  ~TimeData();

  [[nodiscard]] Stock stock() const noexcept { return m_stock; }
  // Loads the days from `from` up to `to`, beside the two weeks from today. `day` is the one whose date and weather
  // nepaliDate() and weather() say.
  void look(std::chrono::local_days day, std::chrono::local_days from, std::chrono::local_days to);
  // Events that touch `span`, in order of their start, without calendars that
  // are hidden. All-day ones come first.
  [[nodiscard]] std::vector<TimeEvent> events(time_rules::Span span) const;
  // "9 Poush 2083" and "Sunny, 19°"; empty when the user has it off, or for a
  // day that has none.
  [[nodiscard]] const std::string& nepaliDate() const noexcept { return m_nepali; }
  [[nodiscard]] const std::string& weather() const noexcept { return m_weather; }

  // The day in the Nepali calendar; nullopt when the user has it off, or for a day that was not looked at.
  [[nodiscard]] std::optional<NepaliDay> nepali(std::chrono::local_days day) const;
  [[nodiscard]] std::string nepaliMonth(int month) const;

  // `done` gets why it did not happen, in words for the log; empty when it did.
  using Done = std::function<void(const std::string& failure)>;
  void add(const QuickEvent& event, Done done);
  // `folder` is that of a calendar on this computer; empty: the first one, which is made when there is none.
  void add(const EventForm& event, const std::string& folder, Done done);
  // The event as a form shows it; nullopt when it is gone.
  void read(const TimeEvent& event, std::function<void(std::optional<EventForm> form)> done);
  // Writes what differs between the two.
  void change(const TimeEvent& event, const EventForm& before, const EventForm& after, Scope scope, Done done);
  void remove(const TimeEvent& event, Scope scope, Done done);
  void undo(Done done);

  [[nodiscard]] const std::vector<TimeCalendar>& calendars() const noexcept { return m_calendars; }
  [[nodiscard]] bool hidden(const std::string& calendar) const;
  void setHidden(const std::string& calendar, bool hide);
  // The symbol that stands for the calendar: the user's choice, else a guess
  // from its name.
  [[nodiscard]] std::string sign(const std::string& calendar) const;
  void setSign(const std::string& calendar, const std::string& symbol);
  [[nodiscard]] static std::string guessSign(const std::string& calendar);

  // Where the user is, awake as the user set it.
  [[nodiscard]] const time_rules::City& home() const noexcept { return m_home; }
  [[nodiscard]] const std::vector<time_rules::City>& cities() const noexcept { return m_cities; }
  void setHome(const time_rules::City& home);
  void setCities(std::vector<time_rules::City> cities);
  // The user and everyone in the cities.
  [[nodiscard]] std::vector<time_rules::City> everyone() const;
  // The city that an event is about: its title or place names the city or
  // someone there.
  [[nodiscard]] const time_rules::City* cityOf(const TimeEvent& event) const;

  // time.toml as text and back. Part: entries without a known time zone are left out. None: the text is not TOML, and
  // `home` and `cities` stay as they are.
  enum class Read : std::uint8_t { All, Part, None };
  [[nodiscard]] static std::string write(const time_rules::City& home, const std::vector<time_rules::City>& cities);
  static Read read(const std::string& text, time_rules::City& home, std::vector<time_rules::City>& cities);

private:
  void load();
  void takeEvents(const std::string& text);
  void takeCalendars(const std::string& text);
  void takeDay(const std::string& text);
  void takeDates(const std::string& text);
  void saveCities();
  void readCities();
  void edit(const char* method, const std::string& fields, Done done);
  // Runs `take` with the answer of `method`; an answer to an older load is
  // dropped.
  void
  ask(const char* method, const std::vector<std::string>& arguments, void (TimeData::*take)(const std::string& text));

  StateStore& m_state;
  std::function<void()> m_changed;
  std::unique_ptr<sdbus::IProxy> m_proxy;
  NameOwnerWatch m_owner;
  ConfigFile m_file;
  bool m_leftOut = false; // the file holds something that is not in m_cities
  Signal<>::ScopedConnection m_fileChanged;
  Stock m_stock = Stock::Loading;
  std::chrono::local_days m_day{};
  std::chrono::local_days m_from{};
  std::chrono::local_days m_to{};
  std::uint64_t m_loads = 0;
  std::vector<TimeEvent> m_events;
  std::vector<TimeCalendar> m_calendars;
  std::vector<TimeCalendar> m_local;
  std::string m_nepali;
  std::chrono::local_days m_datesFrom{};
  std::vector<std::optional<NepaliDay>> m_dates;
  std::vector<std::string> m_nepaliMonths;
  std::string m_weather;
  time_rules::City m_home;
  std::vector<time_rules::City> m_cities;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
