#pragma once

#include "app/config_file.h"
#include "dbus/name_owner_watch.h"
#include "time_rules.h"
#include "ui/signal.h"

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
  bool quiet = false; // time kept free for oneself: its calendar has the moon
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
  // Loads the two weeks from `day` on, beside those from today.
  void look(std::chrono::local_days day);
  // Events that touch `span`, in order of their start, without calendars that
  // are hidden. All-day ones come first.
  [[nodiscard]] std::vector<TimeEvent> events(time_rules::Span span) const;
  // "9 Poush 2083" and "Sunny, 19°"; empty when the user has it off, or for a
  // day that has none.
  [[nodiscard]] const std::string& nepaliDate() const noexcept { return m_nepali; }
  [[nodiscard]] const std::string& weather() const noexcept { return m_weather; }

  // `done` gets why it did not happen, in words for the log; empty when it did.
  using Done = std::function<void(const std::string& failure)>;
  void add(const QuickEvent& event, Done done);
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

  // time.toml as text and back; a broken file is no cities.
  [[nodiscard]] static std::string write(const time_rules::City& home, const std::vector<time_rules::City>& cities);
  static void read(const std::string& text, time_rules::City& home, std::vector<time_rules::City>& cities);

private:
  void load();
  void takeEvents(const std::string& text);
  void takeCalendars(const std::string& text);
  void takeDay(const std::string& text);
  void saveCities();
  void readCities();
  void call(const char* method, Done done);
  // Runs `take` with the answer of `method`; an answer to an older load is
  // dropped.
  void
  ask(const char* method, const std::vector<std::string>& arguments, void (TimeData::*take)(const std::string& text));

  StateStore& m_state;
  std::function<void()> m_changed;
  std::unique_ptr<sdbus::IProxy> m_proxy;
  NameOwnerWatch m_owner;
  ConfigFile m_file;
  Signal<>::ScopedConnection m_fileChanged;
  Stock m_stock = Stock::Loading;
  std::chrono::local_days m_day{};
  std::uint64_t m_loads = 0;
  std::vector<TimeEvent> m_events;
  std::vector<TimeCalendar> m_calendars;
  std::vector<TimeCalendar> m_local;
  std::string m_nepali;
  std::string m_weather;
  time_rules::City m_home;
  std::vector<time_rules::City> m_cities;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
