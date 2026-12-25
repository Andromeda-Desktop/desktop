#pragma once

#include "time_data.h"
#include "ui/controls/scroll_view.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class AlarmData;
class Button;
class CountdownRingNode;
class Flex;
class Input;
class Label;
class Node;
class Stopwatch;
class TimerData;
struct TimeTimer;
namespace time_parts {
  class Sheet;
}

// Today, Alarms, Timers with the stopwatch, and World clocks (the pictures are in the pull request). A page is
// built whole for the width it gets.
class TimePages {
public:
  struct Actions {
    std::function<void(std::chrono::local_days day)> show;
    std::function<void(const std::string& typed)> typed; // the field changed
    std::function<bool(std::uint32_t sym, std::uint32_t modifiers)> fieldKey;
    std::function<void()> add; // what the field says
    std::function<void()> undo;
    std::function<void(const std::string& url)> open;
    std::function<void(time_rules::Span hour)> plan; // an event in the hour that was found
    std::function<void()> addCity;
    std::function<void(std::size_t city)> editCity; // 0: where the user is
    std::function<void()> changed;                  // a part changed in place
    std::function<void(std::chrono::local_days day)> week;
    std::function<void(std::chrono::local_days day)> month;
    std::function<void(bool nepali)> dates; // which calendar the month is of
    std::function<void(const TimeEvent& event)> edit;
    std::function<void(time_rules::Span span)> create;
    std::function<void(const TimeEvent& event, time_rules::Span span)> move;
    std::function<void(const TimeEvent& event)> remove;
    std::function<void()> settled; // a drag ended
    std::function<void()> newAlarm;
    std::function<void(std::uint32_t id)> editAlarm;
    std::function<void(std::uint32_t id, bool on)> alarmOn;
    std::function<void(std::uint32_t id)> stopAlarm;
    std::function<void(int minutes)> startTimer;
    std::function<void(std::uint32_t id, bool pause)> holdTimer;
    std::function<void(std::uint32_t id)> addMinute;
    std::function<void(std::uint32_t id)> stopTimer;
    struct {
      std::function<void(bool shown)> show; // it, or the timers
      std::function<void()> toggle;
      std::function<void()> lap;
      std::function<void()> reset;
    } stopwatch;
  };

  // The line under what was typed: when it would be, or what was just added.
  struct Field {
    std::string typed;
    std::string says;
    bool good = false; // Return adds it
    bool undo = false;
  };

  TimePages(TimeData& data, Actions actions) : m_data(data), m_actions(std::move(actions)) {}

  // Both take the content's size in px.
  [[nodiscard]] std::unique_ptr<Node>
  today(std::chrono::local_days day, const Field& shown, Input** input, float width, float height, float scale);
  [[nodiscard]] std::unique_ptr<Node> world(float width, float height, float scale);
  [[nodiscard]] std::unique_ptr<Node>
  alarms(const AlarmData& data, const Field& shown, int firstWeekday, float width, float height, float scale);
  [[nodiscard]] std::unique_ptr<Node> timers(const TimerData& data, float width, float height, float scale);
  // Shows what is left now, in place.
  void countTimers(const TimerData& data);
  // The other half of the timers page.
  [[nodiscard]] std::unique_ptr<Node> stopwatch(const Stopwatch& watch, float width, float height, float scale);
  void countStopwatch(const Stopwatch& watch);
  // The week and the month that hold `day`; `shown` says what was just changed. `firstWeekday`: 0 is Sunday.
  [[nodiscard]] std::unique_ptr<Node>
  week(std::chrono::local_days day, const Field& shown, int firstWeekday, float width, float height, float scale);
  [[nodiscard]] std::unique_ptr<Node> month(
      std::chrono::local_days day, const Field& shown, int firstWeekday, bool nepali, float width, float height,
      float scale
  );
  // The first day of the month before, of or after the one that holds `day`.
  [[nodiscard]] std::chrono::local_days monthStart(std::chrono::local_days day, bool nepali, int by) const;
  // A drag on the week is under way: a rebuild would end it.
  [[nodiscard]] bool busy() const noexcept { return m_busy; }
  // "2026-12-20 at 100,200 day 120 hour 48": where the hours of the week are in the window, for the log and the tests;
  // empty while another page shows.
  [[nodiscard]] std::string weekPlace() const;
  // "at 1187,378": the middle of the first alarm's switch in the window, for the log and the tests.
  [[nodiscard]] std::string alarmPlace() const;
  // Where the buttons of the timers page are, for the tests: those of the first timer or of the stopwatch, then the
  // lengths, and last the one that shows the other half.
  [[nodiscard]] std::string timerPlaces() const;
  // The page that shows goes, with what the two above look at.
  void leave() {
    m_weekGrid = m_alarmSwitch = nullptr;
    m_timersShown.clear();
    m_timerButtons.clear();
    m_stopwatchShown = {};
    m_lapShown = nullptr;
    m_timerViews = nullptr;
  }
  // The week opens at the hours that matter again.
  void forgetScroll() { m_weekPlaced = false; }
  // Shows what `field` says without a rebuild.
  void setField(const Field& field);

  // The hour that the user picked on the ruler; nullopt: the best one of the
  // day.
  std::optional<time_rules::Span> hour;

private:
  [[nodiscard]] std::unique_ptr<Node>
  scrolled(std::unique_ptr<Flex> page, ScrollViewState& state, float width, float height) const;
  [[nodiscard]] float inner(float width) const;
  [[nodiscard]] std::unique_ptr<Flex>
  title(const std::string& title, const std::string& note, std::unique_ptr<Node> end) const;
  // Two arrows around a button, after what was just changed with its Undo.
  struct Steps {
    const char* before;
    const char* after;
    std::string middle;
    std::function<void()> onBefore;
    std::function<void()> onMiddle;
    std::function<void()> onAfter;
  };
  // What was just changed, with its Undo.
  void said(Flex& row, const Field& shown) const;
  [[nodiscard]] std::unique_ptr<Flex> steps(const Steps& steps, const Field* shown) const;
  // An event over whole days, on the week and the month.
  void bar(time_parts::Sheet& sheet, const TimeEvent& event, float x, float y, float width, std::int64_t now) const;
  // "3 more": the day has them all.
  void more(time_parts::Sheet& sheet, int count, std::chrono::local_days day, float x, float y, float width) const;
  [[nodiscard]] std::unique_ptr<Node> field(const Field& shown, Input** input);
  [[nodiscard]] std::unique_ptr<Node> timeline(std::chrono::local_days day, float width);
  [[nodiscard]] std::unique_ptr<Flex> plans(std::chrono::local_days day);
  [[nodiscard]] std::unique_ptr<Flex> dayAfter(std::chrono::local_days day);
  [[nodiscard]] std::unique_ptr<Flex> closed() const;
  [[nodiscard]] std::string noteOf(const TimeEvent& event) const;
  // The parts of a timer on the page that change by the second.
  struct TimerShown {
    std::uint32_t id = 0;
    Label* time = nullptr;
    CountdownRingNode* ring = nullptr;
  };
  [[nodiscard]] std::unique_ptr<Flex> ring(float size, float thickness, TimerShown& shown) const;
  // `words`: the button says what it does, else its tooltip does.
  [[nodiscard]] std::unique_ptr<Button>
  timerButton(const char* symbol, const std::string& says, bool words, std::function<void()> onClick) const;
  [[nodiscard]] std::unique_ptr<Button> pauseButton(const TimeTimer& timer, bool words) const;
  [[nodiscard]] std::unique_ptr<Flex> firstTimer(const TimeTimer& timer);
  [[nodiscard]] std::unique_ptr<Flex> furtherTimer(const TimeTimer& timer);
  [[nodiscard]] std::unique_ptr<Flex> stopwatchCard(const Stopwatch& watch);
  [[nodiscard]] std::unique_ptr<Flex> lapList(const Stopwatch& watch);
  // Picks the timers or the stopwatch.
  [[nodiscard]] std::unique_ptr<Node> timerViews(bool stopwatch);

  TimeData& m_data;
  Actions m_actions;
  float m_scale = 1.0F;
  ScrollViewState m_todayScroll;
  ScrollViewState m_worldScroll;
  ScrollViewState m_weekScroll;
  ScrollViewState m_monthScroll;
  ScrollViewState m_alarmScroll;
  ScrollViewState m_timerScroll;
  ScrollViewState m_stopwatchScroll;
  std::vector<TimerShown> m_timersShown; // of the page that shows
  std::vector<Node*> m_timerButtons;
  TimerShown m_stopwatchShown;
  Label* m_lapShown = nullptr;
  Node* m_timerViews = nullptr;
  bool m_stopwatchView = false; // what m_timerViews has selected
  bool m_weekPlaced = false;
  Node* m_weekGrid = nullptr; // of the page that shows
  Node* m_alarmSwitch = nullptr;
  std::chrono::local_days m_weekFirst{};
  float m_weekX = 0.0F; // of its first day in the grid, logical px
  float m_weekDay = 0.0F;
  bool m_busy = false;
  Label* m_fieldSays = nullptr;
  Node* m_fieldKey = nullptr;
  Node* m_fieldUndo = nullptr;
};
