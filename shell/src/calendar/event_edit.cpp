#include "calendar/event_edit.h"

#include "calendar/calendar_types.h"
#include "calendar/ical_library.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <format>
#include <stdexcept>
#include <utility>

namespace calendar {

  namespace {

    using namespace std::chrono;

    // Occurrences looked at before a rule counts as endless.
    constexpr int kMaxOccurrences = 100'000;

    // How a property writes its time: a date, a time without zone, UTC, or a time in the zone `tzid` of the file.
    struct TimeForm {
      enum class Kind : std::uint8_t { Date, Floating, Utc, Zoned };
      Kind kind = Kind::Floating;
      std::string tzid;
      icaltimezone* zone = nullptr;

      [[nodiscard]] bool date() const noexcept { return kind == Kind::Date; }
      bool operator==(const TimeForm& other) const { return kind == other.kind && tzid == other.tzid; }
    };

    struct WrittenTime {
      local_seconds wall;
      bool date = false;
      bool utc = false;
    };

    local_seconds dayOf(local_seconds wall) { return floor<days>(wall); }

    // "20261225", "20261225T130000" or "20261225T130000Z".
    std::optional<WrittenTime> parseTime(std::string_view text) {
      const auto number = [&](std::size_t at, std::size_t length) {
        int value = -1;
        if (at + length <= text.size()) {
          const char* first = text.data() + at;
          if (const auto [end, error] = std::from_chars(first, first + length, value);
              error != std::errc{} || end != first + length) {
            value = -1;
          }
        }
        return value;
      };
      const int y = number(0, 4);
      const int m = number(4, 2);
      const int d = number(6, 2);
      if (y < 0 || m < 0 || d < 0) {
        return std::nullopt;
      }
      const year_month_day ymd{year{y}, month{static_cast<unsigned>(m)}, day{static_cast<unsigned>(d)}};
      if (!ymd.ok()) {
        return std::nullopt;
      }
      if (text.size() == 8) {
        return WrittenTime{.wall = local_days{ymd}, .date = true};
      }
      const int h = number(9, 2);
      const int min = number(11, 2);
      const int s = number(13, 2);
      const bool utc = text.size() == 16 && text.back() == 'Z';
      if (text[8] != 'T' || h < 0 || min < 0 || s < 0 || (text.size() != 15 && !utc)) {
        return std::nullopt;
      }
      return WrittenTime{.wall = local_days{ymd} + hours{h} + minutes{min} + seconds{s}, .utc = utc};
    }

    std::string timeText(local_seconds wall, bool date, bool utc = false) {
      return date ? std::format("{:%Y%m%d}", floor<days>(wall))
                  : std::format("{:%Y%m%dT%H%M%S}{}", wall, utc ? "Z" : "");
    }

    icaltimetype icalTime(local_seconds wall, const TimeForm& form) {
      const local_days day = floor<days>(wall);
      const year_month_day ymd{day};
      const hh_mm_ss time{wall - day};
      icaltimetype t = form.date() ? libical().icaltime_null_date() : libical().icaltime_null_time();
      t.year = static_cast<int>(ymd.year());
      t.month = static_cast<int>(static_cast<unsigned>(ymd.month()));
      t.day = static_cast<int>(static_cast<unsigned>(ymd.day()));
      if (form.date()) {
        t.is_date = 1;
        return t;
      }
      t.is_date = 0;
      t.hour = static_cast<int>(time.hours().count());
      t.minute = static_cast<int>(time.minutes().count());
      t.second = static_cast<int>(time.seconds().count());
      t.zone = form.kind == TimeForm::Kind::Zoned ? form.zone
          : form.kind == TimeForm::Kind::Utc      ? libical().icaltimezone_get_utc_timezone()
                                                  : nullptr;
      return t;
    }

    // The same conversion the reader makes, so an occurrence written here is the one it reads back.
    TimePoint instantOf(local_seconds wall, const TimeForm& form) { return timePointFromICal(icalTime(wall, form)); }

    local_seconds wallOf(TimePoint instant, const TimeForm& form) {
      const sys_seconds utc = floor<seconds>(instant);
      switch (form.kind) {
      case TimeForm::Kind::Utc:
        break;
      case TimeForm::Kind::Zoned: {
        const icaltimetype t =
            libical().icaltime_from_timet_with_zone(static_cast<time_t>(utc.time_since_epoch().count()), 0, form.zone);
        const year_month_day ymd{
            year{t.year}, month{static_cast<unsigned>(t.month)}, day{static_cast<unsigned>(t.day)}
        };
        return local_days{ymd} + hours{t.hour} + minutes{t.minute} + seconds{t.second};
      }
      case TimeForm::Kind::Date:
      case TimeForm::Kind::Floating:
        try {
          const local_seconds wall = floor<seconds>(current_zone()->to_local(utc));
          return form.date() ? dayOf(wall) : wall;
        } catch (const std::runtime_error&) {
          break; // no time zone database: the reader takes UTC too
        }
      }
      return local_seconds{utc.time_since_epoch()};
    }

    // The IANA name in a TZID. Other apps put a path in front: "/freeassociation.sourceforge.net/Tzfile/Europe/Berlin".
    std::string ianaName(std::string_view tzid) {
      for (std::string_view name = tzid; !name.empty();) {
        try {
          return std::string{locate_zone(name)->name() == name ? name : std::string_view{locate_zone(name)->name()}};
        } catch (const std::runtime_error&) {
          const auto slash = name.find('/');
          if (slash == std::string_view::npos) {
            break;
          }
          name.remove_prefix(slash + 1);
        }
      }
      return std::string{tzid};
    }

    std::string takeText(char* text) {
      std::string out = text != nullptr ? text : "";
      libical().icalmemory_free_buffer(text);
      return out;
    }

    std::string componentText(icalcomponent* component) {
      return takeText(libical().icalcomponent_as_ical_string_r(component));
    }

    ICalComponentPtr parseComponent(const std::string& text) {
      return ICalComponentPtr{libical().icalcomponent_new_from_string(text.c_str())};
    }

    std::string valueText(icalproperty* property) {
      return property == nullptr ? std::string{} : takeText(libical().icalproperty_get_value_as_string_r(property));
    }

    std::string tzidOf(icalproperty* property) {
      const icalparameter* parameter =
          property == nullptr ? nullptr : libical().icalproperty_get_first_parameter(property, ICAL_TZID_PARAMETER);
      const char* tzid = parameter == nullptr ? nullptr : libical().icalparameter_get_tzid(parameter);
      return tzid != nullptr ? tzid : "";
    }

    icalproperty* firstProperty(icalcomponent* component, icalproperty_kind kind) {
      return libical().icalcomponent_get_first_property(component, kind);
    }

    std::vector<icalproperty*> propertiesOf(icalcomponent* component, icalproperty_kind kind) {
      std::vector<icalproperty*> out;
      for (icalproperty* p = firstProperty(component, kind); p != nullptr;
           p = libical().icalcomponent_get_next_property(component, kind)) {
        out.push_back(p);
      }
      return out;
    }

    void dropProperty(icalcomponent* component, icalproperty* property) {
      libical().icalcomponent_remove_property(component, property);
      libical().icalproperty_free(property);
    }

    void dropProperties(icalcomponent* component, icalproperty_kind kind) {
      for (icalproperty* property : propertiesOf(component, kind)) {
        dropProperty(component, property);
      }
    }

    void dropComponent(icalcomponent* component) {
      libical().icalcomponent_remove_component(libical().icalcomponent_get_parent(component), component);
      libical().icalcomponent_free(component);
    }

    // False when libical cannot read `line`.
    bool addLine(icalcomponent* component, const std::string& line) {
      icalproperty* property = libical().icalproperty_new_from_string(line.c_str());
      if (property == nullptr) {
        return false;
      }
      libical().icalcomponent_add_property(component, property);
      return true;
    }

    std::string escapeText(std::string_view text) {
      std::string out;
      out.reserve(text.size());
      for (const char c : text) {
        if (c == '\\' || c == ';' || c == ',') {
          out += '\\';
        }
        if (c == '\n') {
          out += "\\n";
        } else if (static_cast<unsigned char>(c) >= 0x20 || c == '\t') {
          out += c; // other control characters are not allowed in a value
        }
      }
      return out;
    }

    void setText(icalcomponent* component, icalproperty_kind kind, std::string_view name, const std::string& text) {
      dropProperties(component, kind);
      if (!text.empty()) {
        addLine(component, std::format("{}:{}", name, escapeText(text)));
      }
    }

    void addTime(icalcomponent* component, std::string_view name, local_seconds wall, const TimeForm& form) {
      std::string parameters;
      if (form.date()) {
        parameters = ";VALUE=DATE";
      } else if (form.kind == TimeForm::Kind::Zoned) {
        // Quoted when the name holds a character that would end the parameter.
        parameters = form.tzid.find_first_of(":;,") == std::string::npos ? std::format(";TZID={}", form.tzid)
                                                                         : std::format(";TZID=\"{}\"", form.tzid);
      }
      addLine(
          component,
          std::format("{}{}:{}", name, parameters, timeText(wall, form.date(), form.kind == TimeForm::Kind::Utc))
      );
    }

    std::string triggerText(std::int32_t leadSeconds) {
      return leadSeconds % 60 == 0 && leadSeconds != 0 ? std::format("-PT{}M", leadSeconds / 60)
          : leadSeconds == 0                           ? "PT0S"
                                                       : std::format("-PT{}S", leadSeconds);
    }

    void setReminders(icalcomponent* component, const EventDraft& draft) {
      std::vector<icalcomponent*> old;
      for (icalcomponent* alarm = libical().icalcomponent_get_first_component(component, ICAL_VALARM_COMPONENT);
           alarm != nullptr; alarm = libical().icalcomponent_get_next_component(component, ICAL_VALARM_COMPONENT)) {
        // An e-mail reminder is the server's; it stays.
        if (alarmActionIsNotifiable(alarm) || alarmSaysNone(alarm)) {
          old.push_back(alarm);
        }
      }
      std::ranges::for_each(old, dropComponent);
      if (!draft.reminderLeadSeconds.has_value()) {
        return;
      }
      const auto add = [&](const std::string& body) {
        if (auto alarm = parseComponent("BEGIN:VALARM\r\n" + body + "END:VALARM\r\n"); alarm != nullptr) {
          libical().icalcomponent_add_component(component, alarm.release());
        }
      };
      for (const std::int32_t lead : *draft.reminderLeadSeconds) {
        add(std::format(
            "ACTION:DISPLAY\r\nDESCRIPTION:{}\r\nTRIGGER:{}\r\n", escapeText(draft.title.empty() ? "-" : draft.title),
            triggerText(lead)
        ));
      }
      if (draft.reminderLeadSeconds->empty()) {
        // "No reminder", with the date Apple's calendars write.
        add("ACTION:NONE\r\nTRIGGER;VALUE=DATE-TIME:19760401T005545Z\r\n");
      }
    }

    void touch(icalcomponent* component, TimePoint now) {
      int sequence = 0;
      const std::string old = valueText(firstProperty(component, ICAL_SEQUENCE_PROPERTY));
      std::from_chars(old.data(), old.data() + old.size(), sequence);
      const std::string stamp = std::format("{:%Y%m%dT%H%M%SZ}", floor<seconds>(now));
      for (const icalproperty_kind kind : {ICAL_SEQUENCE_PROPERTY, ICAL_DTSTAMP_PROPERTY, ICAL_LASTMODIFIED_PROPERTY}) {
        dropProperties(component, kind);
      }
      addLine(component, std::format("SEQUENCE:{}", sequence + 1));
      addLine(component, "DTSTAMP:" + stamp);
      addLine(component, "LAST-MODIFIED:" + stamp);
    }

    // The parts of an RRULE value, in their order.
    class Rule {
    public:
      explicit Rule(std::string_view text) {
        while (!text.empty()) {
          const auto end = std::min(text.find(';'), text.size());
          const std::string_view part = text.substr(0, end);
          text.remove_prefix(std::min(end + 1, text.size()));
          if (const auto equals = part.find('='); equals != std::string_view::npos) {
            std::string name{part.substr(0, equals)};
            std::ranges::transform(name, name.begin(), [](unsigned char c) { return std::toupper(c); });
            m_parts.emplace_back(std::move(name), part.substr(equals + 1));
          }
        }
      }

      [[nodiscard]] std::string get(std::string_view name) const {
        const auto it = std::ranges::find(m_parts, name, &Part::first);
        return it != m_parts.end() ? it->second : std::string{};
      }
      void set(std::string_view name, std::string value) {
        if (const auto it = std::ranges::find(m_parts, name, &Part::first); it != m_parts.end()) {
          it->second = std::move(value);
        } else {
          m_parts.emplace_back(name, std::move(value));
        }
      }
      void drop(std::string_view name) {
        std::erase_if(m_parts, [&](const Part& part) { return part.first == name; });
      }
      // The names of the BY... parts.
      [[nodiscard]] std::vector<std::string> byParts() const {
        std::vector<std::string> out;
        for (const Part& part : m_parts) {
          if (part.first.starts_with("BY")) {
            out.push_back(part.first);
          }
        }
        return out;
      }
      [[nodiscard]] std::string text() const {
        std::string out;
        for (const auto& [name, value] : m_parts) {
          out += std::format("{}{}={}", out.empty() ? "" : ";", name, value);
        }
        return out;
      }

    private:
      using Part = std::pair<std::string, std::string>;
      std::vector<Part> m_parts;
    };

    // Zone data from libical starts in the 19th century. Drops what stopped before 1970 but the last of it, which is
    // what 1970 starts with.
    void dropOldZoneRules(icalcomponent* zone) {
      constexpr local_seconds kKept = local_days{1970y / January / 1};
      std::vector<std::pair<local_seconds, icalcomponent*>> old;
      for (icalcomponent* part = libical().icalcomponent_get_first_component(zone, ICAL_ANY_COMPONENT); part != nullptr;
           part = libical().icalcomponent_get_next_component(zone, ICAL_ANY_COMPONENT)) {
        local_seconds last = local_seconds::min();
        bool ended = true;
        for (const icalproperty_kind kind : {ICAL_DTSTART_PROPERTY, ICAL_RDATE_PROPERTY}) {
          for (icalproperty* property : propertiesOf(part, kind)) {
            if (const auto time = parseTime(valueText(property)); time.has_value()) {
              last = std::max(last, time->wall);
            }
          }
        }
        for (icalproperty* property : propertiesOf(part, ICAL_RRULE_PROPERTY)) {
          const auto until = parseTime(Rule{valueText(property)}.get("UNTIL"));
          ended = ended && until.has_value();
          last = until.has_value() ? std::max(last, until->wall) : last;
        }
        if (ended && last < kKept) {
          old.emplace_back(last, part);
        }
      }
      std::ranges::sort(old);
      for (std::size_t i = 0; i + 1 < old.size(); ++i) {
        dropComponent(old[i].second);
      }
    }

    // The zone named `tzid`, added to the calendar when it is not in there yet; null when nobody knows it.
    icaltimezone* zoneIn(icalcomponent* calendar, const std::string& tzid) {
      if (icaltimezone* zone = libical().icalcomponent_get_timezone(calendar, tzid.c_str()); zone != nullptr) {
        return zone;
      }
      icaltimezone* builtin = libical().icaltimezone_get_builtin_timezone(tzid.c_str());
      icalcomponent* source = builtin != nullptr ? libical().icaltimezone_get_component(builtin) : nullptr;
      if (source == nullptr) {
        return nullptr;
      }
      ICalComponentPtr copy = parseComponent(componentText(source));
      if (copy == nullptr) {
        return nullptr;
      }
      // libical's own copy carries a TZID with its path in front.
      dropProperties(copy.get(), ICAL_TZID_PROPERTY);
      addLine(copy.get(), "TZID:" + tzid);
      dropOldZoneRules(copy.get());
      libical().icalcomponent_add_component(calendar, copy.release());
      return libical().icalcomponent_get_timezone(calendar, tzid.c_str());
    }

    // The events of one id in a parsed file.
    class SeriesText {
    public:
      struct Exception {
        icalcomponent* component = nullptr;
        TimePoint occurrence;
      };

      EditStatus load(std::string_view ics, const std::string& id) {
        m_root = parseComponent(std::string{ics});
        if (m_root == nullptr) {
          return EditStatus::Unreadable;
        }
        if (!writesBackUnchanged()) {
          return EditStatus::Unreadable;
        }
        std::vector<icalcomponent*> events;
        collectVEvents(m_root.get(), events);
        std::vector<icalcomponent*> exceptions;
        for (icalcomponent* event : events) {
          const char* uid = libical().icalcomponent_get_uid(event);
          if (uid == nullptr || id != uid) {
            continue;
          }
          if (firstProperty(event, ICAL_RECURRENCEID_PROPERTY) != nullptr) {
            exceptions.push_back(event);
          } else if (m_master == nullptr) {
            m_master = event;
          }
        }
        if (m_master == nullptr && exceptions.empty()) {
          return EditStatus::NotFound;
        }
        m_calendar = libical().icalcomponent_get_parent(m_master != nullptr ? m_master : exceptions.front());
        if (m_master != nullptr) {
          const auto form = formOf(firstProperty(m_master, ICAL_DTSTART_PROPERTY));
          if (!form.has_value()) {
            return EditStatus::Unreadable;
          }
          m_form = *form;
        }
        for (icalcomponent* exception : exceptions) {
          const TimePoint occurrence = recurrenceTime(exception);
          m_exceptions.push_back({.component = exception, .occurrence = occurrence});
        }
        return EditStatus::Done;
      }

      [[nodiscard]] icalcomponent* master() const noexcept { return m_master; }
      [[nodiscard]] icalcomponent* calendar() const noexcept { return m_calendar; }
      [[nodiscard]] const TimeForm& form() const noexcept { return m_form; }
      void setForm(TimeForm form) { m_form = std::move(form); }
      [[nodiscard]] std::vector<Exception>& exceptions() noexcept { return m_exceptions; }
      [[nodiscard]] bool repeats() const {
        return m_master != nullptr
            && (firstProperty(m_master, ICAL_RRULE_PROPERTY) != nullptr
                || firstProperty(m_master, ICAL_RDATE_PROPERTY) != nullptr);
      }

      [[nodiscard]] icalcomponent* exceptionAt(std::optional<TimePoint> occurrence) const {
        const auto it =
            std::ranges::find_if(m_exceptions, [&](const Exception& e) { return e.occurrence == occurrence; });
        return it != m_exceptions.end() ? it->component : nullptr;
      }

      void dropExceptions(const auto& unwanted) {
        std::erase_if(m_exceptions, [&](const Exception& exception) {
          if (!unwanted(exception)) {
            return false;
          }
          dropComponent(exception.component);
          return true;
        });
      }

      // How a time property is written; nullopt when the file does not define its zone.
      [[nodiscard]] std::optional<TimeForm> formOf(icalproperty* property) const {
        const auto time = parseTime(valueText(property));
        if (!time.has_value()) {
          return std::nullopt;
        }
        if (time->date) {
          return TimeForm{.kind = TimeForm::Kind::Date};
        }
        if (time->utc) {
          return TimeForm{.kind = TimeForm::Kind::Utc};
        }
        std::string tzid = tzidOf(property);
        if (tzid.empty()) {
          return TimeForm{.kind = TimeForm::Kind::Floating};
        }
        icaltimezone* zone = libical().icalcomponent_get_timezone(m_calendar, tzid.c_str());
        // The reader takes a time in a zone that the file does not define as floating.
        return zone != nullptr ? TimeForm{.kind = TimeForm::Kind::Zoned, .tzid = std::move(tzid), .zone = zone}
                               : TimeForm{.kind = TimeForm::Kind::Floating};
      }

      // A time property on the wall clock of `form`.
      [[nodiscard]] std::optional<local_seconds> wallIn(icalproperty* property, const TimeForm& form) const {
        const auto own = formOf(property);
        const auto time = parseTime(valueText(property));
        if (!own.has_value() || !time.has_value()) {
          return std::nullopt;
        }
        return *own == form ? time->wall : wallOf(instantOf(time->wall, *own), form);
      }

      // The form for a draft's times. Keeps `current` when the zone stays the same.
      [[nodiscard]] std::optional<TimeForm> formFor(const EventDraft& draft, const TimeForm& current) {
        if (draft.allDay) {
          return TimeForm{.kind = TimeForm::Kind::Date};
        }
        if (!current.date() && draft.timeZone == zoneName(current)) {
          return current;
        }
        if (draft.timeZone.empty()) {
          return TimeForm{.kind = TimeForm::Kind::Floating};
        }
        if (draft.timeZone == "UTC") {
          return TimeForm{.kind = TimeForm::Kind::Utc};
        }
        icaltimezone* zone = zoneIn(m_calendar, draft.timeZone);
        if (zone == nullptr) {
          return std::nullopt;
        }
        return TimeForm{.kind = TimeForm::Kind::Zoned, .tzid = draft.timeZone, .zone = zone};
      }

      [[nodiscard]] static std::string zoneName(const TimeForm& form) {
        switch (form.kind) {
        case TimeForm::Kind::Zoned:
          return ianaName(form.tzid);
        case TimeForm::Kind::Utc:
          return "UTC";
        case TimeForm::Kind::Date:
        case TimeForm::Kind::Floating:
          break;
        }
        return {};
      }

      [[nodiscard]] std::optional<EventDraft> read(icalcomponent* component) const {
        icalproperty* startProperty = firstProperty(component, ICAL_DTSTART_PROPERTY);
        const auto form = formOf(startProperty);
        if (!form.has_value()) {
          return std::nullopt;
        }
        const auto text = [](const char* value) { return std::string{value != nullptr ? value : ""}; };
        EventDraft draft{
            .title = text(libical().icalcomponent_get_summary(component)),
            .location = text(libical().icalcomponent_get_location(component)),
            .notes = text(libical().icalcomponent_get_description(component)),
            .allDay = form->date(),
            .start = parseTime(valueText(startProperty))->wall,
            .timeZone = zoneName(*form),
        };
        const TimePoint start = instantOf(draft.start, *form);
        const TimePoint end = timePointFromICal(libical().icalcomponent_get_dtend(component));
        draft.end = end > start ? wallOf(end, *form) : draft.start;
        if (draft.allDay) {
          draft.end = std::max(draft.end, draft.start + days{1});
        }
        if (m_master != nullptr) {
          draft.rule = valueText(firstProperty(m_master, ICAL_RRULE_PROPERTY));
        }
        draft.reminderLeadSeconds =
            componentReminders(component, CalendarEvent{.start = start, .end = std::max(start, end)}, repeats());
        return draft;
      }

      // The event as it stands at `occurrence`.
      [[nodiscard]] std::optional<EventDraft> readAt(std::optional<TimePoint> occurrence) const {
        if (icalcomponent* exception = exceptionAt(occurrence); exception != nullptr) {
          return read(exception);
        }
        if (m_master == nullptr) {
          return std::nullopt;
        }
        auto draft = read(m_master);
        if (draft.has_value() && occurrence.has_value() && repeats()) {
          const seconds shift = wallOf(*occurrence, m_form) - draft->start;
          draft->start += shift;
          draft->end += shift;
        }
        return draft;
      }

      // Calls `visit` with each occurrence of the rules and the added dates, the removed ones too. It stops when
      // `visit` returns false, and after kMaxOccurrences. False when a rule is not valid.
      bool eachOccurrence(const auto& visit) const {
        const icaltimetype start = libical().icalcomponent_get_dtstart(m_master);
        const auto rules = propertiesOf(m_master, ICAL_RRULE_PROPERTY);
        for (icalproperty* rule : rules) {
          const ICalRecurPtr iterator = newRuleIterator(rule, start);
          if (iterator == nullptr) {
            return false;
          }
          for (int i = 0; i < kMaxOccurrences; ++i) {
            const icaltimetype next = libical().icalrecur_iterator_next(iterator.get());
            if (libical().icaltime_is_null_time(next) != 0 || !visit(timePointFromICal(next))) {
              break;
            }
          }
        }
        if (rules.empty() && !visit(timePointFromICal(start))) {
          return true;
        }
        for (icalproperty* added : propertiesOf(m_master, ICAL_RDATE_PROPERTY)) {
          const icaldatetimeperiodtype date = libical().icalproperty_get_rdate(added);
          const bool period = libical().icaltime_is_null_time(date.time) != 0;
          if (const auto wall = wallIn(added, m_form); wall.has_value() && !period) {
            visit(instantOf(*wall, m_form));
          } else if (period) {
            visit(timePointFromICal(date.period.start));
          }
        }
        return true;
      }

      [[nodiscard]] bool isOccurrence(TimePoint occurrence) const {
        bool found = false;
        eachOccurrence([&](TimePoint t) {
          found = found || t == occurrence;
          return t < occurrence;
        });
        return found;
      }

      [[nodiscard]] int occurrencesBefore(TimePoint occurrence) const {
        int count = 0;
        eachOccurrence([&](TimePoint t) {
          count += t < occurrence ? 1 : 0;
          return t < occurrence;
        });
        return count;
      }

      [[nodiscard]] std::vector<TimePoint> removedOccurrences() const {
        std::vector<TimePoint> out;
        for (icalproperty* removed : propertiesOf(m_master, ICAL_EXDATE_PROPERTY)) {
          if (const auto wall = wallIn(removed, m_form); wall.has_value()) {
            out.push_back(instantOf(*wall, m_form));
          }
        }
        return out;
      }

      [[nodiscard]] bool showsNothing() const {
        if (!m_exceptions.empty()) {
          return false;
        }
        const auto removed = removedOccurrences();
        bool shown = false;
        eachOccurrence([&](TimePoint t) {
          shown = shown || !std::ranges::contains(removed, t);
          return !shown;
        });
        return !shown;
      }

      void dropAll() {
        dropExceptions([](const Exception&) { return true; });
        if (m_master != nullptr) {
          dropComponent(std::exchange(m_master, nullptr));
        }
      }

      // nullopt when the file holds nothing but its header and time zones.
      [[nodiscard]] std::optional<std::string> text() const {
        const auto holds = [](const auto& self, icalcomponent* component) -> bool {
          for (icalcomponent* child = libical().icalcomponent_get_first_component(component, ICAL_ANY_COMPONENT);
               child != nullptr; child = libical().icalcomponent_get_next_component(component, ICAL_ANY_COMPONENT)) {
            const icalcomponent_kind kind = libical().icalcomponent_isa(child);
            if (kind != ICAL_VTIMEZONE_COMPONENT && (kind != ICAL_VCALENDAR_COMPONENT || self(self, child))) {
              return true;
            }
          }
          return false;
        };
        return holds(holds, m_root.get()) ? std::optional{componentText(m_root.get())} : std::nullopt;
      }

    private:
      // libical replaces a line it cannot read with X-LIC-ERROR, so writing the text back would lose that line. An
      // empty property ("LOCATION:") says nothing and may go.
      [[nodiscard]] bool writesBackUnchanged() {
        const auto clean = [](const auto& self, icalcomponent* component) -> bool {
          for (icalproperty* error : propertiesOf(component, ICAL_XLICERROR_PROPERTY)) {
            if (!valueText(error).starts_with("No value for ")) {
              return false;
            }
            dropProperty(component, error);
          }
          for (icalcomponent* child = libical().icalcomponent_get_first_component(component, ICAL_ANY_COMPONENT);
               child != nullptr; child = libical().icalcomponent_get_next_component(component, ICAL_ANY_COMPONENT)) {
            if (!self(self, child)) {
              return false;
            }
          }
          return true;
        };
        return libical().icalcomponent_count_errors(m_root.get()) == 0 || clean(clean, m_root.get());
      }

      ICalComponentPtr m_root;
      icalcomponent* m_calendar = nullptr;
      icalcomponent* m_master = nullptr;
      TimeForm m_form;
      std::vector<Exception> m_exceptions;
    };

    bool timesDiffer(const EventDraft& a, const EventDraft& b) {
      return a.start != b.start || a.end != b.end || a.allDay != b.allDay || a.timeZone != b.timeZone;
    }

    bool validTimes(const EventDraft& draft) {
      return draft.allDay
          ? draft.end > draft.start && dayOf(draft.start) == draft.start && dayOf(draft.end) == draft.end
          : draft.end >= draft.start;
    }

    void setTimes(icalcomponent* component, local_seconds start, local_seconds end, const TimeForm& form) {
      for (const icalproperty_kind kind : {ICAL_DTSTART_PROPERTY, ICAL_DTEND_PROPERTY, ICAL_DURATION_PROPERTY}) {
        dropProperties(component, kind);
      }
      addTime(component, "DTSTART", start, form);
      addTime(component, "DTEND", end, form);
    }

    // Writes the texts and reminders that differ between `from` and `to`. With `own`, what the component
    // shows now, a field that was changed there alone stays.
    void
    setFields(icalcomponent* component, const EventDraft& from, const EventDraft& to, const EventDraft* own = nullptr) {
      const auto changes = [&](auto field) {
        return from.*field != to.*field && (own == nullptr || own->*field == from.*field);
      };
      if (changes(&EventDraft::title)) {
        setText(component, ICAL_SUMMARY_PROPERTY, "SUMMARY", to.title);
      }
      if (changes(&EventDraft::location)) {
        setText(component, ICAL_LOCATION_PROPERTY, "LOCATION", to.location);
      }
      if (changes(&EventDraft::notes)) {
        setText(component, ICAL_DESCRIPTION_PROPERTY, "DESCRIPTION", to.notes);
        // The same notes as HTML, which other apps show first.
        for (icalproperty* property : propertiesOf(component, ICAL_X_PROPERTY)) {
          const char* name = libical().icalproperty_get_x_name(property);
          if (name != nullptr && std::string_view{name} == "X-ALT-DESC") {
            dropProperty(component, property);
          }
        }
      }
      if (changes(&EventDraft::reminderLeadSeconds)) {
        setReminders(component, to);
      }
    }

    constexpr std::array<std::string_view, 7> kWeekdays{"SU", "MO", "TU", "WE", "TH", "FR", "SA"};

    std::string_view weekdayText(local_seconds wall) { return kWeekdays[weekday{floor<days>(wall)}.c_encoding()]; }

    // The rule after its events moved from `from` to `to`. nullopt when the new day has no place in it.
    std::optional<std::string> movedRule(
        const std::string& text, local_seconds from, const TimeForm& fromForm, local_seconds to, const TimeForm& toForm
    ) {
      Rule rule{text};
      if (dayOf(from) != dayOf(to)) {
        const year_month_day oldDay{floor<days>(from)};
        const year_month_day newDay{floor<days>(to)};
        for (const std::string& name : rule.byParts()) {
          const std::string value = rule.get(name);
          const auto oldNumber = static_cast<unsigned>(oldDay.day());
          const auto oldMonth = static_cast<unsigned>(oldDay.month());
          if (name == "BYDAY" && rule.get("FREQ") == "WEEKLY" && value == weekdayText(from)) {
            rule.set(name, std::string{weekdayText(to)});
          } else if (name == "BYMONTHDAY" && value == std::to_string(oldNumber)) {
            rule.set(name, std::to_string(static_cast<unsigned>(newDay.day())));
          } else if (name == "BYMONTH" && value == std::to_string(oldMonth)) {
            rule.set(name, std::to_string(static_cast<unsigned>(newDay.month())));
          } else {
            return std::nullopt;
          }
        }
      }
      if (const auto until = parseTime(rule.get("UNTIL")); until.has_value()) {
        local_seconds last = until->utc       ? wallOf(TimePoint{sys_seconds{until->wall.time_since_epoch()}}, fromForm)
            : until->date && !fromForm.date() ? until->wall + days{1} - seconds{1}
                                              : until->wall;
        last += to - from;
        const bool utc = toForm.kind == TimeForm::Kind::Utc || toForm.kind == TimeForm::Kind::Zoned;
        rule.set(
            "UNTIL",
            utc ? std::format("{:%Y%m%dT%H%M%SZ}", floor<seconds>(instantOf(last, toForm)))
                : timeText(last, toForm.date())
        );
      }
      return rule.text();
    }

    // Moves the start to the rule's first day: a start that the rule does not produce is read differently by every
    // calendar. False when the rule is not valid.
    bool startOnRule(SeriesText& series) {
      icalproperty* rule = firstProperty(series.master(), ICAL_RRULE_PROPERTY);
      if (rule == nullptr) {
        return true;
      }
      const ICalRecurPtr iterator = newRuleIterator(rule, libical().icalcomponent_get_dtstart(series.master()));
      const icaltimetype first =
          iterator != nullptr ? libical().icalrecur_iterator_next(iterator.get()) : libical().icaltime_null_time();
      if (libical().icaltime_is_null_time(first) != 0) {
        return false;
      }
      const auto draft = series.read(series.master());
      const local_seconds start = wallOf(timePointFromICal(first), series.form());
      if (draft.has_value() && start != draft->start) {
        setTimes(series.master(), start, start + (draft->end - draft->start), series.form());
      }
      return true;
    }

    // `draft` for the whole series, seen from `occurrence`.
    EditStatus
    changeAll(SeriesText& series, std::optional<TimePoint> occurrence, const EventDraft& draft, TimePoint now) {
      const auto shown = series.readAt(occurrence);
      const auto old = series.master() != nullptr ? series.read(series.master()) : std::nullopt;
      if (!shown.has_value() || !old.has_value()) {
        return EditStatus::NotFound;
      }
      icalcomponent* master = series.master();
      const TimeForm oldForm = series.form();
      const bool repeated = series.repeats();
      const bool newRule = draft.rule != shown->rule;
      // The series' own texts and reminders, with what the edit changed.
      EventDraft fields = *old;
      const auto take = [&](auto field) {
        if (draft.*field != (*shown).*field) {
          fields.*field = draft.*field;
        }
      };
      take(&EventDraft::title);
      take(&EventDraft::location);
      take(&EventDraft::notes);
      take(&EventDraft::reminderLeadSeconds);
      setFields(master, *old, fields);

      const local_seconds from = repeated && occurrence.has_value() ? wallOf(*occurrence, oldForm) : old->start;
      const bool moves = timesDiffer(draft, *shown);
      const auto form = moves ? series.formFor(draft, oldForm) : std::optional{oldForm};
      if (!form.has_value()) {
        return EditStatus::Invalid;
      }
      const seconds shift = moves ? draft.start - from : seconds{0};
      const seconds length = moves ? draft.end - draft.start : old->end - old->start;
      const auto shifted = [&](local_seconds wall) { return form->date() ? dayOf(wall + shift) : wall + shift; };
      const bool rewrite = shift != seconds{0} || *form != oldForm;

      if (rewrite && repeated) {
        // EXRULE and periods are rare enough not to move them wrongly.
        if (firstProperty(master, ICAL_EXRULE_PROPERTY) != nullptr
            || propertiesOf(master, ICAL_RRULE_PROPERTY).size() > 1
            || std::ranges::any_of(propertiesOf(master, ICAL_RDATE_PROPERTY), [](icalproperty* added) {
                 return libical().icaltime_is_null_time(libical().icalproperty_get_rdate(added).time) != 0;
               })) {
          return EditStatus::RuleTooRich;
        }
        const std::string rule = valueText(firstProperty(master, ICAL_RRULE_PROPERTY));
        if (!newRule && !rule.empty()) {
          const auto moved = movedRule(rule, from, oldForm, from + shift, *form);
          if (!moved.has_value()) {
            return EditStatus::RuleTooRich;
          }
          dropProperties(master, ICAL_RRULE_PROPERTY);
          addLine(master, "RRULE:" + *moved);
        }
        for (const auto& [kind, name] :
             {std::pair{ICAL_EXDATE_PROPERTY, "EXDATE"}, std::pair{ICAL_RDATE_PROPERTY, "RDATE"}}) {
          for (icalproperty* property : propertiesOf(master, kind)) {
            const auto wall = series.wallIn(property, oldForm);
            dropProperty(master, property);
            if (wall.has_value()) {
              addTime(master, name, shifted(*wall), *form);
            }
          }
        }
      }
      if (moves) {
        const local_seconds start = shifted(old->start);
        setTimes(master, start, start + length, *form);
        series.setForm(*form);
      }

      for (SeriesText::Exception& exception : series.exceptions()) {
        const auto own = series.read(exception.component);
        if (!own.has_value()) {
          continue;
        }
        const bool edited = exception.occurrence == occurrence;
        if (edited) {
          setFields(exception.component, *shown, draft);
        } else {
          setFields(exception.component, *old, fields, &*own);
        }
        if (moves) {
          const local_seconds place = wallOf(exception.occurrence, oldForm);
          // The edited one takes the time it was given; another goes along unless it was moved on its own.
          if (edited
              || (own->start == place
                  && own->timeZone == old->timeZone
                  && own->allDay == old->allDay
                  && own->end - own->start == old->end - old->start)) {
            setTimes(exception.component, shifted(place), shifted(place) + length, *form);
          }
          dropProperties(exception.component, ICAL_RECURRENCEID_PROPERTY);
          addTime(exception.component, "RECURRENCE-ID", shifted(place), *form);
          exception.occurrence = instantOf(shifted(place), *form);
        }
        touch(exception.component, now);
      }

      if (newRule) {
        dropProperties(master, ICAL_RRULE_PROPERTY);
        if (draft.rule.empty()) {
          // It happens once now: on the day that was edited.
          dropProperties(master, ICAL_RDATE_PROPERTY);
          dropProperties(master, ICAL_EXDATE_PROPERTY);
          series.dropExceptions([](const SeriesText::Exception&) { return true; });
          setFields(master, fields, draft);
          setTimes(master, draft.start, draft.end, *form);
        } else {
          if (!addLine(master, "RRULE:" + draft.rule) || !startOnRule(series)) {
            return EditStatus::Invalid;
          }
          series.dropExceptions([&](const SeriesText::Exception& e) { return !series.isOccurrence(e.occurrence); });
        }
      }
      touch(master, now);
      return EditStatus::Done;
    }

    EditStatus changeOne(SeriesText& series, TimePoint occurrence, const EventDraft& draft, TimePoint now) {
      const auto shown = series.readAt(occurrence);
      if (!shown.has_value()) {
        return EditStatus::NotFound;
      }
      icalcomponent* component = series.exceptionAt(occurrence);
      if (component == nullptr) {
        if (series.master() == nullptr
            || !series.isOccurrence(occurrence)
            || std::ranges::contains(series.removedOccurrences(), occurrence)) {
          return EditStatus::NotFound;
        }
        ICalComponentPtr copy = parseComponent(componentText(series.master()));
        if (copy == nullptr) {
          return EditStatus::Unreadable;
        }
        component = copy.get();
        libical().icalcomponent_add_component(series.calendar(), copy.release());
        for (const icalproperty_kind kind :
             {ICAL_RRULE_PROPERTY, ICAL_RDATE_PROPERTY, ICAL_EXDATE_PROPERTY, ICAL_EXRULE_PROPERTY}) {
          dropProperties(component, kind);
        }
        addTime(component, "RECURRENCE-ID", wallOf(occurrence, series.form()), series.form());
        setTimes(component, shown->start, shown->end, series.form());
      }
      setFields(component, *shown, draft);
      if (timesDiffer(draft, *shown)) {
        const auto form = series.formFor(draft, *series.formOf(firstProperty(component, ICAL_DTSTART_PROPERTY)));
        if (!form.has_value()) {
          return EditStatus::Invalid;
        }
        setTimes(component, draft.start, draft.end, *form);
      }
      touch(component, now);
      return EditStatus::Done;
    }

    // Drops what comes at or after `occurrence` (`keepLater` false), or before it (true).
    void cutSeries(SeriesText& series, TimePoint occurrence, bool keepLater) {
      icalcomponent* master = series.master();
      const TimeForm& form = series.form();
      for (const icalproperty_kind kind : {ICAL_EXDATE_PROPERTY, ICAL_RDATE_PROPERTY}) {
        for (icalproperty* property : propertiesOf(master, kind)) {
          const auto wall = series.wallIn(property, form);
          if (wall.has_value() && (instantOf(*wall, form) >= occurrence) != keepLater) {
            dropProperty(master, property);
          }
        }
      }
      series.dropExceptions([&](const SeriesText::Exception& e) { return (e.occurrence >= occurrence) != keepLater; });
    }

    void endBefore(SeriesText& series, TimePoint occurrence) {
      icalcomponent* master = series.master();
      const TimeForm& form = series.form();
      for (icalproperty* property : propertiesOf(master, ICAL_RRULE_PROPERTY)) {
        Rule rule{valueText(property)};
        rule.drop("COUNT");
        const bool utc = form.kind == TimeForm::Kind::Utc || form.kind == TimeForm::Kind::Zoned;
        rule.set(
            "UNTIL",
            utc ? std::format("{:%Y%m%dT%H%M%SZ}", floor<seconds>(occurrence) - seconds{1})
                : form.date() ? timeText(wallOf(occurrence, form) - days{1}, true)
                              : timeText(wallOf(occurrence, form) - seconds{1}, false)
        );
        dropProperty(master, property);
        addLine(master, "RRULE:" + rule.text());
      }
      cutSeries(series, occurrence, false);
    }

    TextEdit failed(EditStatus status) { return {.status = status}; }

  } // namespace

  TextEdit newEventText(const EventDraft& draft, const std::string& id, TimePoint now) {
    if (!validTimes(draft)) {
      return failed(EditStatus::Invalid);
    }
    const std::string stamp = std::format("{:%Y%m%dT%H%M%SZ}", floor<seconds>(now));
    SeriesText series;
    const EditStatus loaded = series.load(
        std::format(
            "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//Andromeda//Calendar//EN\r\nBEGIN:VEVENT\r\nUID:{}\r\n"
            "DTSTAMP:{}\r\nCREATED:{}\r\nDTSTART:{}\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n",
            escapeText(id), stamp, stamp, timeText(draft.start, false)
        ),
        id
    );
    if (loaded != EditStatus::Done) {
      return failed(EditStatus::Invalid);
    }
    const auto form = series.formFor(draft, TimeForm{.kind = TimeForm::Kind::Date});
    if (!form.has_value()) {
      return failed(EditStatus::Invalid);
    }
    setTimes(series.master(), draft.start, draft.end, *form);
    series.setForm(*form);
    setFields(series.master(), EventDraft{}, draft);
    if (!draft.rule.empty() && (!addLine(series.master(), "RRULE:" + draft.rule) || !startOnRule(series))) {
      return failed(EditStatus::Invalid);
    }
    return {.text = series.text()};
  }

  std::optional<EventDraft>
  readEvent(std::string_view ics, const std::string& id, std::optional<TimePoint> occurrence) {
    SeriesText series;
    return series.load(ics, id) == EditStatus::Done ? series.readAt(occurrence) : std::nullopt;
  }

  TextEdit changeEvent(
      std::string_view ics, const std::string& id, std::optional<TimePoint> occurrence, EditScope scope,
      const EventDraft& draft, const std::string& laterId, TimePoint now
  ) {
    if (!validTimes(draft)) {
      return failed(EditStatus::Invalid);
    }
    SeriesText series;
    if (const EditStatus loaded = series.load(ics, id); loaded != EditStatus::Done) {
      return failed(loaded);
    }
    const auto shown = series.readAt(occurrence);
    if (!shown.has_value()) {
      return failed(EditStatus::NotFound);
    }
    if (*shown == draft) {
      return {.text = std::string{ics}};
    }
    // An invitation to one date of a series comes without the series.
    const bool alone = series.master() == nullptr;
    if (occurrence.has_value() && (alone || (scope == EditScope::This && series.repeats()))) {
      const EditStatus status = changeOne(series, *occurrence, draft, now);
      return status == EditStatus::Done ? TextEdit{.text = series.text()} : failed(status);
    }
    if (scope == EditScope::ThisAndLater && occurrence.has_value() && series.repeats()) {
      const int before = series.occurrencesBefore(*occurrence);
      if (before > 0) {
        // The later events become a series of their own, which then changes as a whole.
        SeriesText later;
        if (const EditStatus loaded = later.load(ics, id); loaded != EditStatus::Done) {
          return failed(loaded);
        }
        for (icalproperty* property : propertiesOf(later.master(), ICAL_RRULE_PROPERTY)) {
          Rule rule{valueText(property)};
          int count = 0;
          const std::string old = rule.get("COUNT");
          std::from_chars(old.data(), old.data() + old.size(), count);
          if (count > 0) {
            rule.set("COUNT", std::to_string(std::max(1, count - before)));
            dropProperty(later.master(), property);
            addLine(later.master(), "RRULE:" + rule.text());
          }
        }
        cutSeries(later, *occurrence, true);
        const auto first = later.read(later.master());
        const local_seconds start = wallOf(*occurrence, later.form());
        setTimes(later.master(), start, start + (first->end - first->start), later.form());
        std::vector<icalcomponent*> events;
        collectVEvents(later.calendar(), events);
        for (icalcomponent* event : events) {
          const char* uid = libical().icalcomponent_get_uid(event);
          if (uid == nullptr || id != uid) {
            dropComponent(event); // another event of the same file
            continue;
          }
          dropProperties(event, ICAL_UID_PROPERTY);
          addLine(event, "UID:" + escapeText(laterId));
        }
        EventDraft wanted = draft;
        if (draft.rule == shown->rule) {
          wanted.rule = valueText(firstProperty(later.master(), ICAL_RRULE_PROPERTY));
        }
        if (const EditStatus status = changeAll(later, occurrence, wanted, now); status != EditStatus::Done) {
          return failed(status);
        }
        endBefore(series, *occurrence);
        touch(series.master(), now);
        return {.text = series.text(), .laterText = later.text().value_or(""), .laterId = laterId};
      }
    }
    const EditStatus status = changeAll(series, occurrence, draft, now);
    return status == EditStatus::Done ? TextEdit{.text = series.text()} : failed(status);
  }

  TextEdit removeEvent(
      std::string_view ics, const std::string& id, std::optional<TimePoint> occurrence, EditScope scope, TimePoint now
  ) {
    SeriesText series;
    if (const EditStatus loaded = series.load(ics, id); loaded != EditStatus::Done) {
      return failed(loaded);
    }
    if (scope != EditScope::All && occurrence.has_value() && series.repeats()) {
      if (scope == EditScope::This) {
        if (series.exceptionAt(occurrence) == nullptr && !series.isOccurrence(*occurrence)) {
          return failed(EditStatus::NotFound);
        }
        series.dropExceptions([&](const SeriesText::Exception& e) { return e.occurrence == occurrence; });
        addTime(series.master(), "EXDATE", wallOf(*occurrence, series.form()), series.form());
      } else if (series.occurrencesBefore(*occurrence) > 0) {
        endBefore(series, *occurrence);
      } else {
        series.dropAll();
        return {.text = series.text()};
      }
      touch(series.master(), now);
      if (series.showsNothing()) {
        series.dropAll();
      }
      return {.text = series.text()};
    }
    if (series.master() == nullptr && series.exceptionAt(occurrence) != nullptr) {
      series.dropExceptions([&](const SeriesText::Exception& e) { return e.occurrence == occurrence; });
    } else {
      series.dropAll();
    }
    return {.text = series.text()};
  }

} // namespace calendar
