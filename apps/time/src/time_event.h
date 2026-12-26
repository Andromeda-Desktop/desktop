#pragma once

#include "time_data.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class Flex;
class Input;

// The form of an event: a new one, a change, or what is known of one that cannot be changed here.
namespace time_event {

  struct Draft {
    std::optional<TimeEvent> event; // nullopt: a new one
    EventForm before;               // as it is in the calendar
    EventForm form;
    bool editable = true;
    Scope scope = Scope::This;
    std::string folder; // of the calendar for a new event; empty: the first one
    // What stands in the fields for the time, also while it is no time.
    std::string from;
    std::string to;
    int extraDays = 0;     // that it takes beyond a time that ends the same day or the next night
    bool picking = false;  // the month shows
    bool everyone = false; // says the time in each of the cities
    std::chrono::year_month month{};

    [[nodiscard]] bool series() const { return event.has_value() && event->occurrence.has_value(); }
  };

  struct Actions {
    std::function<void(Input& title)> built; // the name's field, each time the form is built
    std::function<void()> redraw;            // builds the form again from the draft
    std::function<void()> cancel;
    std::function<void()> save;
    std::function<void()> remove;
    std::function<void(const std::string& url)> open;
  };

  [[nodiscard]] std::shared_ptr<Draft> newDraft(time_rules::Span span, bool allDay);
  [[nodiscard]] std::shared_ptr<Draft> draftOf(const TimeEvent& event, EventForm form);
  // Without the form from its file: what the page knows of it, to look at.
  [[nodiscard]] std::shared_ptr<Draft> viewOf(const TimeEvent& event);
  // Puts another time into the form, with its length.
  void setSpan(Draft& draft, time_rules::Span span);

  // All-day: every day the event touches. Back: an hour of its first day.
  void setAllDay(Draft& draft, bool all);

  // Takes the times out of the fields; false while the form cannot be saved.
  [[nodiscard]] bool settle(Draft& draft);
  // "Every Thursday", "Every weekday"; empty for once.
  [[nodiscard]] std::string repeatText(const std::string& rule, std::chrono::local_days day);
  // What else is there then: "At the same time as Focus", "Nothing else then".
  [[nodiscard]] std::string clashText(const TimeData& data, const Draft& draft);

  [[nodiscard]] std::unique_ptr<Flex> sheet(
      const std::shared_ptr<Draft>& draft, const TimeData& data, const Actions& actions, int firstWeekday, float scale
  );

} // namespace time_event
