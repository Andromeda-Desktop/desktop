#pragma once

#include "calendar/calendar_types.h"
#include "shell/desktop/cards/card_model.h"
#include "shell/desktop/widget_grid.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace desktop_cards {

  enum class DayState : std::uint8_t { NoAccount, Loading, Unavailable, Ready };

  // How one configured calendar account's syncing stands.
  struct DayAccount {
    bool failed = false;
    std::optional<std::chrono::system_clock::time_point> lastSynced;
    // Why the last sync failed, for a card with nothing to show.
    std::string reason;
  };

  struct DayInput {
    bool enabled = false;
    std::vector<DayAccount> accounts;
    // Whether the events of the last run or sync have been read; an empty list before that says nothing.
    bool loaded = false;
    std::span<const CalendarEvent> events;
    // 0 is Sunday.
    int firstDayOfWeek = 1;
    bool hour24 = true;
    std::chrono::system_clock::time_point now;
  };

  // A bar of the day's timeline, as shares of the shown hours.
  struct DayBar {
    float from = 0.0F;
    float to = 0.0F;
    std::string color;

    bool operator==(const DayBar&) const = default;
  };

  // The hours under the timeline: the first, three between and the last.
  inline constexpr std::size_t kDayHourLabels = 5;

  struct DayTimeline {
    int firstHour = 8;
    int lastHour = 20;
    std::vector<DayBar> bars;
    // Where now is, on today's timeline while it lies in the shown hours.
    std::optional<float> now;
    std::array<std::string, kDayHourLabels> hours;

    bool operator==(const DayTimeline&) const = default;
  };

  // One of the large card's next events.
  struct DayRow {
    std::string title;
    std::string when;
    std::string color;
    bool soon = false;

    bool operator==(const DayRow&) const = default;
  };

  struct DayCell {
    int day = 0;
    int column = 0;
    int row = 0;
    bool past = false;
    bool today = false;
    // One colour per dot, at most three.
    std::vector<std::string> colors;
    // What the screen reader says for the day.
    std::string name;
    // "YYYY-MM-DD", for the calendar page.
    std::string date;

    bool operator==(const DayCell&) const = default;
  };

  // Every line and state a "Your day" card of one size shows.
  struct DayCardData {
    DayState state = DayState::Loading;
    CardNotice notice;
    // Since when the events have not been updated; empty while syncing works.
    std::string stale;

    // Small.
    std::string weekday;
    std::string dayNumber;
    std::string smallTitle;
    std::string smallWhen;
    std::string smallColor;
    bool soon = false;

    // Medium.
    std::string caption;
    std::string title;
    std::string after;
    std::string countdown;
    DayTimeline timeline;

    // Large.
    std::string month;
    std::string year;
    std::array<std::string, 7> weekdays;
    std::vector<DayCell> cells;
    std::vector<DayRow> rows;
    int weeks = 0;

    bool operator==(const DayCardData&) const = default;
  };

  [[nodiscard]] DayCardData dayCard(const DayInput& input, desktop_widgets::WidgetSize size);

  // How long until something shown moves on by the clock; empty when nothing shown depends on it.
  [[nodiscard]] std::optional<std::chrono::milliseconds>
  dayNextChange(const DayInput& input, desktop_widgets::WidgetSize size);

} // namespace desktop_cards
