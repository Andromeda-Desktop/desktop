#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Edits to the text of an .ics file. No files and no services here: text in, text out. What an edit does not name
// (guests, attachments, properties of other apps, other events in the file) stays as it is.
namespace calendar {

  // What a person can set on an event. Times are what a clock on the wall shows in `timeZone`.
  struct EventDraft {
    std::string title;
    std::string location;
    std::string notes;
    bool allDay = false;
    std::chrono::local_seconds start;
    std::chrono::local_seconds end; // all-day: midnight after the last day
    // An IANA name ("Asia/Kathmandu"), or empty for a time that is the same on every clock ("floating").
    std::string timeZone;
    // The RRULE value ("FREQ=WEEKLY;BYDAY=TH"), empty for an event that happens once.
    std::string rule;
    // As CalendarEvent::reminderLeadSeconds: nullopt = the default lead, empty = no reminder.
    std::optional<std::vector<std::int32_t>> reminderLeadSeconds;

    bool operator==(const EventDraft&) const = default;
  };

  // Which events of a series an edit changes.
  enum class EditScope : std::uint8_t { This, ThisAndLater, All };

  enum class EditStatus : std::uint8_t {
    Done,
    NotFound,    // the file no longer holds this event or occurrence
    Invalid,     // an end before the start, an unknown time zone or a rule that is not valid
    Unreadable,  // the file holds something libical cannot write back unchanged
    RuleTooRich, // the new day does not fit a rule with several days ("Monday to Friday"); the rule has to change too
    // From the callers that write files (local_events, CalendarService):
    FileChanged, // another program wrote the file meanwhile
    FileError,   // the disk refused
    NoCalendar,  // no calendar on this computer takes events
    NothingToUndo,
  };

  struct TextEdit {
    EditStatus status = EditStatus::Done;
    std::optional<std::string> text; // the file's new text; nullopt when it holds no event any more
    // ThisAndLater splits a series: the later events, for a file of their own.
    std::string laterText;
    std::string laterId;
  };

  using TimePoint = std::chrono::system_clock::time_point;

  // A new file with one event. Status is Done or Invalid.
  [[nodiscard]] TextEdit newEventText(const EventDraft& draft, const std::string& id, TimePoint now);

  // The event as a form shows it. `occurrence` is CalendarEvent::occurrence.
  [[nodiscard]] std::optional<EventDraft>
  readEvent(std::string_view ics, const std::string& id, std::optional<TimePoint> occurrence);

  // Makes the event look like `draft`. Only what differs from readEvent() is written. `laterId` names the new series
  // of a ThisAndLater split.
  [[nodiscard]] TextEdit changeEvent(
      std::string_view ics, const std::string& id, std::optional<TimePoint> occurrence, EditScope scope,
      const EventDraft& draft, const std::string& laterId, TimePoint now
  );

  [[nodiscard]] TextEdit removeEvent(
      std::string_view ics, const std::string& id, std::optional<TimePoint> occurrence, EditScope scope, TimePoint now
  );

} // namespace calendar
