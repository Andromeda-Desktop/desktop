#pragma once

#include "alarm_data.h"
#include "app/desk_app.h"
#include "core/files/directory_watcher.h"
#include "core/shown_timer.h"
#include "core/signal.h"
#include "quick_event.h"
#include "stopwatch.h"
#include "time_data.h"
#include "time_pages.h"
#include "timer_data.h"

#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

class Input;
class TimeSidebar;
namespace alarm_form {
  struct Draft;
}
namespace time_event {
  struct Draft;
}

// The Time app: one window over the shell's calendars, alarms and timers and the user's cities.
class TimeWindow final : public DeskApp {
public:
  static constexpr const char* kAppId = "dev.andromeda.Time";

  TimeWindow();
  ~TimeWindow() override;

private:
  enum class Page : std::uint8_t { Today, Week, Month, Alarms, Timers, World };

  void startup() override;
  AppWindow& createWindow() override;
  void windowClosed(AppWindow& window) override;
  void action(
      const std::string& name, const std::vector<std::string>& parameter, const std::string& activationToken
  ) override;

  void rebuild();
  void go(Page page);
  void showDay(std::chrono::local_days day, Page page = Page::Today);
  // The day, week or month before or after.
  void step(int by);
  [[nodiscard]] int firstWeekday() const;
  // Follows the clock while the window shows: the next build is at the next
  // minute.
  void followClock();
  // Counts while a timer or the stopwatch runs and the window shows: by the second, or by the tenth on the stopwatch's
  // own page.
  void followTimers();
  [[nodiscard]] bool stopwatchShows() const noexcept { return m_page == Page::Timers && m_stopwatchPage; }
  void showStopwatch(bool shown);
  // Keeps what `change` did to it.
  void changeStopwatch(const std::function<void(const Stopwatch::Moment& now)>& change);
  void toggleStopwatch();
  // Space and L on its page.
  [[nodiscard]] bool stopwatchKey(const KeyboardEvent& event);
  // What the first timer says at the end of its row in the sidebar, or the stopwatch when there is none.
  [[nodiscard]] std::string timerCount() const;
  [[nodiscard]] std::unique_ptr<Node> buildSidebar(float width, float height);

  void typed(const std::string& text);
  void addTyped();
  void undo();
  void focusField();
  void openLink(const std::string& address);
  void openCalendarMenu(const std::string& calendar, float x, float y);

  // `everyone`: with the hour in each of the cities.
  void newEvent(time_rules::Span span, bool everyone);
  // `span`: another time that the form starts with.
  void openEvent(const TimeEvent& event, std::optional<time_rules::Span> span);
  void showEvent(std::shared_ptr<time_event::Draft> draft);
  void saveEvent(const std::shared_ptr<time_event::Draft>& kept);
  void moveEvent(const TimeEvent& event, time_rules::Span span);
  void removeEvent(const TimeEvent& event, Scope scope);
  void showAlarm(std::shared_ptr<alarm_form::Draft> draft);
  // Saves `alarm` as one of the list; nullopt: a new one. Undo puts back `before`; nullopt: takes it out again. `again`
  // shows the form as it was, after an alarm that was not saved.
  void saveAlarm(
      std::optional<std::uint32_t> id, const AlarmForm& alarm, std::optional<AlarmForm> before, const std::string& says,
      std::function<void()> again = {}
  );
  void removeAlarm(std::uint32_t id);
  // Says how it ended; `undo` runs when the user takes it back, `again` after the alert that it failed.
  [[nodiscard]] AlarmData::Done alarmEnded(
      const std::string& says, std::function<void(std::uint32_t id)> undo, std::function<void()> again = {}
  );
  // Says how an edit ended, with Undo; `again` runs after the alert that it failed.
  [[nodiscard]] TimeData::Done ended(const std::string& says, bool changed, std::function<void()> again = {});
  // After the control that calls it is done with its own event.
  [[nodiscard]] std::function<void()> later(std::function<void()> run);
  void closeSheet();
  void chooseCity();
  // 0: where the user is; past the last one: `city` is new.
  void editCity(std::size_t index, time_rules::City city);
  void failed(const std::string& why, bool changed, std::function<void()> again = {});
  void alert(std::string title, std::string body, std::function<void()> again);

  DirectoryWatcher m_watcher;
  std::unique_ptr<TimeData> m_data;
  std::unique_ptr<AlarmData> m_alarms;
  std::unique_ptr<TimerData> m_timers;
  Stopwatch m_stopwatch;
  bool m_stopwatchPage = false;      // Timers shows it
  std::function<void()> m_alarmUndo; // of what Alarms says; goes when it shows something else
  std::unique_ptr<TimePages> m_pages;
  Signal<>::ScopedConnection m_paletteChanged;
  AppWindow* m_window = nullptr;
  TimeSidebar* m_sidebar = nullptr;
  Input* m_field = nullptr;
  Page m_page = Page::Today;
  std::chrono::local_days m_today{};
  std::chrono::local_days m_day{};
  std::chrono::year_month m_month{};
  TimePages::Field m_says;
  bool m_wantsFieldFocus = false;
  bool m_late = false;                                           // a rebuild waits for a sheet or a drag
  std::optional<std::pair<std::size_t, std::size_t>> m_selected; // in the field, over a rebuild
  std::unique_ptr<ShownTimer> m_clock;
  std::unique_ptr<ShownTimer> m_second;
  std::chrono::milliseconds m_ticks{};     // of m_second
  std::vector<time_rules::Place> m_places; // read at the first use
};
