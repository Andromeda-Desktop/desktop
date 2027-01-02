#pragma once

#include "calendar/calendar_types.h"
#include "core/lazy_library.h"

#include <chrono>
#include <cstdint>
#include <libical/ical.h>
#include <memory>
#include <optional>
#include <vector>

// libical, loaded on first use, and the conversions the calendar reader (ical_parser) and writer (event_edit) share.

// libical 4 renamed the duration call; Debian and Ubuntu ship libical 3.
#if ICAL_CHECK_VERSION(4, 0, 0)
#define LIBICAL_DURATION_SECONDS icaldurationtype_as_utc_seconds
#else
#define LIBICAL_DURATION_SECONDS icaldurationtype_as_int
#endif
// Expands the name before X stringifies it.
#define LIBICAL_X_(X, name) X(name)
// clang-format off
#define LIBICAL_FUNCTIONS(X) \
  X(icalcomponent_add_component) X(icalcomponent_add_property) X(icalcomponent_as_ical_string_r) \
  X(icalcomponent_count_errors) X(icalcomponent_free) X(icalcomponent_get_description) X(icalcomponent_get_dtend) \
  X(icalcomponent_get_dtstart) X(icalcomponent_get_first_component) X(icalcomponent_get_first_property) \
  X(icalcomponent_get_location) X(icalcomponent_get_next_component) X(icalcomponent_get_next_property) \
  X(icalcomponent_get_parent) X(icalcomponent_get_recurrenceid) X(icalcomponent_get_status) \
  X(icalcomponent_get_summary) X(icalcomponent_get_timezone) X(icalcomponent_get_uid) X(icalcomponent_isa) \
  X(icalcomponent_new_from_string) X(icalcomponent_remove_component) X(icalcomponent_remove_property) \
  X(icalmemory_free_buffer) X(icalparameter_get_related) X(icalparameter_get_tzid) X(icalproperty_free) \
  X(icalproperty_get_action) X(icalproperty_get_color) X(icalproperty_get_first_parameter) \
  X(icalproperty_get_rdate) X(icalproperty_get_rrule) X(icalproperty_get_trigger) X(icalproperty_get_url) \
  X(icalproperty_get_value_as_string_r) X(icalproperty_get_x) X(icalproperty_get_x_name) \
  X(icalproperty_new_from_string) X(icalproperty_recurrence_is_excluded) X(icalrecur_iterator_free) \
  X(icalrecur_iterator_new) X(icalrecur_iterator_next) X(icalrecur_iterator_set_start) X(icaltime_as_timet) \
  X(icaltime_as_timet_with_zone) X(icaltime_compare) X(icaltime_convert_to_zone) X(icaltime_from_timet_with_zone) \
  X(icaltime_get_timezone) X(icaltime_is_date) X(icaltime_is_null_time) X(icaltime_is_utc) \
  X(icaltime_is_valid_time) X(icaltime_null_date) X(icaltime_null_time) X(icaltime_span_new) \
  X(icaltimezone_get_builtin_timezone) X(icaltimezone_get_component) X(icaltimezone_get_utc_timezone) \
  X(icaltriggertype_is_bad_trigger) LIBICAL_X_(X, LIBICAL_DURATION_SECONDS)
// clang-format on
LAZY_LIBRARY(LibicalApi, libical, LAZY_SONAME_ICAL, LIBICAL_FUNCTIONS)

namespace calendar {

  struct ICalComponentDeleter {
    void operator()(icalcomponent* component) const {
      if (component != nullptr) {
        libical().icalcomponent_free(component);
      }
    }
  };

  using ICalComponentPtr = std::unique_ptr<icalcomponent, ICalComponentDeleter>;

  struct ICalRecurDeleter {
    void operator()(icalrecur_iterator* iterator) const {
      if (iterator != nullptr) {
        libical().icalrecur_iterator_free(iterator);
      }
    }
  };

  using ICalRecurPtr = std::unique_ptr<icalrecur_iterator, ICalRecurDeleter>;

  // An iterator over the occurrences of an RRULE property from `start`; null when the rule is not valid.
  // `unbounded` is true for a rule without COUNT, whose iterator can start late.
  [[nodiscard]] ICalRecurPtr newRuleIterator(icalproperty* rule, const icaltimetype& start, bool* unbounded = nullptr);

  // A floating time or a date is taken in the system time zone. The epoch for a null or invalid time.
  [[nodiscard]] std::chrono::system_clock::time_point timePointFromICal(icaltimetype t);

  // RECURRENCE-ID with its time zone; libical returns it without. The epoch when there is none.
  [[nodiscard]] std::chrono::system_clock::time_point recurrenceTime(icalcomponent* component);

  // The zone named `tzid`, added to the calendar when it is not in there yet; null when nobody knows it.
  [[nodiscard]] icaltimezone* zoneIn(icalcomponent* calendar, const std::string& tzid);

  // Every VEVENT under `component`, in file order.
  void collectVEvents(icalcomponent* component, std::vector<icalcomponent*>& out);

  // True for a VALARM that this computer shows: DISPLAY, AUDIO or no ACTION.
  [[nodiscard]] bool alarmActionIsNotifiable(icalcomponent* alarm);

  // True for the VALARM with ACTION:NONE by which Apple's calendars, and event_edit, say "no reminder".
  [[nodiscard]] bool alarmSaysNone(icalcomponent* alarm);

  // The reminders of a VEVENT as CalendarEvent::reminderLeadSeconds. `event` gives the start and the end.
  [[nodiscard]] std::optional<std::vector<std::int32_t>>
  componentReminders(icalcomponent* component, const CalendarEvent& event, bool recurring);

} // namespace calendar
