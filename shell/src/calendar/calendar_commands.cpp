#include "calendar/calendar_commands.h"

#include "calendar/calendar_service.h"
#include "calendar/calendar_types.h"
#include "calendar/local_events.h"
#include "util/json_text.h"

#include <chrono>
#include <cstdint>
#include <format>
#include <functional>
#include <nlohmann/json.hpp>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

  using nlohmann::json;
  using namespace std::chrono;

  // "2026-12-25" or "2026-12-25T13:00". Throws on anything else.
  local_seconds timeFrom(const std::string& text) {
    local_seconds time{};
    std::istringstream in{text};
    in >> parse(text.contains('T') ? "%FT%R" : "%F", time);
    if (in.fail() || in.peek() != std::istringstream::traits_type::eof()) {
      throw std::invalid_argument(std::format("not a time: {}", text));
    }
    return time;
  }

  std::string timeText(local_seconds time, bool allDay) {
    return allDay ? std::format("{:%F}", floor<days>(time)) : std::format("{:%FT%R}", time);
  }

  local_seconds localTime(system_clock::time_point time) {
    try {
      return floor<seconds>(current_zone()->to_local(time));
    } catch (const std::runtime_error&) {
      return local_seconds{floor<seconds>(time).time_since_epoch()};
    }
  }

  std::string localZone() {
    try {
      return std::string{current_zone()->name()};
    } catch (const std::runtime_error&) {
      return "UTC";
    }
  }

  json eventJson(const CalendarEvent& event) {
    json out{
        {"id", event.id},
        {"title", event.title},
        {"start", timeText(localTime(event.start), event.allDay)},
        {"end", timeText(localTime(event.end), event.allDay)},
        {"all_day", event.allDay},
        {"calendar", event.calendarName},
        {"color", event.colorHex},
        {"location", event.location},
        {"url", event.url},
        {"declined", event.declined},
        {"editable", !event.path.empty()},
    };
    if (event.occurrence.has_value()) {
      out["occurrence"] = duration_cast<seconds>(event.occurrence->time_since_epoch()).count();
    }
    return out;
  }

  // Puts the fields that `fields` names into the draft.
  void apply(const json& fields, calendar::EventDraft& draft) {
    const auto text = [&](const char* name, std::string& out) {
      if (const auto it = fields.find(name); it != fields.end()) {
        out = it->get<std::string>();
      }
    };
    text("title", draft.title);
    text("location", draft.location);
    text("notes", draft.notes);
    text("time_zone", draft.timeZone);
    text("rule", draft.rule);
    if (const auto it = fields.find("start"); it != fields.end()) {
      const auto start = it->get<std::string>();
      const auto length = draft.end - draft.start;
      const bool allDay = !start.contains('T');
      draft.start = timeFrom(start);
      if (allDay != draft.allDay) {
        draft.allDay = allDay;
        draft.end = draft.start + (allDay ? seconds{days{1}} : seconds{hours{1}});
        if (!fields.contains("time_zone")) {
          draft.timeZone = allDay ? std::string{} : localZone();
        }
      } else {
        draft.end = draft.start + length;
      }
    }
    if (const auto it = fields.find("end"); it != fields.end()) {
      draft.end = timeFrom(it->get<std::string>());
    }
    if (const auto it = fields.find("reminder_minutes"); it != fields.end()) {
      draft.reminderLeadSeconds.reset(); // null: the usual reminder
      if (!it->is_null()) {
        draft.reminderLeadSeconds.emplace();
        for (const std::int32_t lead : it->get<std::vector<std::int32_t>>()) {
          draft.reminderLeadSeconds->push_back(lead * 60);
        }
      }
    }
  }

  // The event that a change or removal names, with its scope.
  std::optional<calendar::EventEdit> named(const CalendarService& calendars, const json& fields) {
    const auto id = fields.at("id").get<std::string>();
    std::optional<system_clock::time_point> occurrence;
    if (const auto it = fields.find("occurrence"); it != fields.end()) {
      occurrence = system_clock::time_point{seconds{it->get<std::int64_t>()}};
    }
    const CalendarEvent* event = calendars.localEvent(id, occurrence);
    if (event == nullptr) {
      return std::nullopt;
    }
    calendar::EventEdit edit{.path = event->path, .id = id, .occurrence = occurrence};
    const auto scope = fields.value("scope", std::string{occurrence.has_value() ? "this" : "all"});
    if (scope == "this") {
      edit.scope = calendar::EditScope::This;
    } else if (scope == "later") {
      edit.scope = calendar::EditScope::ThisAndLater;
    } else if (scope != "all") {
      throw std::invalid_argument("\"scope\" is this, later or all");
    }
    return edit;
  }

} // namespace

namespace calendar_commands {

  std::string events(const CalendarService& calendars, const std::string& fromText, const std::string& toText) {
    const local_seconds from = fromText.empty() ? floor<days>(localTime(system_clock::now())) : timeFrom(fromText);
    const local_seconds to = toText.empty() ? from + days{7} : timeFrom(toText);
    json out = json::array();
    for (const CalendarEvent& event : calendars.snapshot().events) {
      if (localTime(event.start) < to && (localTime(event.end) > from || localTime(event.start) >= from)) {
        out.push_back(eventJson(event));
      }
    }
    return jsonText(out);
  }

  std::string localCalendars(const CalendarService& calendars) {
    json out = json::array();
    for (const calendar::VdirCollection& local : calendars.localCalendars()) {
      out.push_back({{"name", local.name}, {"color", local.colorHex}, {"folder", local.path.string()}});
    }
    return jsonText(out);
  }

  void add(CalendarService& calendars, const json& fields, Done done) {
    calendar::EventDraft draft{.end = local_seconds{hours{1}}, .timeZone = localZone()};
    (void)fields.at("title");
    (void)fields.at("start");
    apply(fields, draft);
    calendars.addEvent(std::move(draft), fields.value("folder", std::string{}), std::move(done));
  }

  void change(CalendarService& calendars, const json& fields, Done done) {
    auto edit = named(calendars, fields);
    if (!edit.has_value()) {
      done({.status = calendar::EditStatus::NotFound});
      return;
    }
    edit->kind = calendar::EventEdit::Kind::Change;
    calendar::EventDraft checked;
    apply(fields, checked); // refuses what cannot be read before anything starts
    calendars.readLocalEvent(
        *edit, [&calendars, fields, edit = *edit, done](std::optional<calendar::EventDraft> draft) {
          if (!draft.has_value()) {
            done({.status = calendar::EditStatus::NotFound});
            return;
          }
          auto change = edit;
          change.draft = std::move(*draft);
          apply(fields, change.draft);
          calendars.editEvent(std::move(change), done);
        }
    );
  }

  void remove(CalendarService& calendars, const json& fields, Done done) {
    auto edit = named(calendars, fields);
    if (!edit.has_value()) {
      done({.status = calendar::EditStatus::NotFound});
      return;
    }
    edit->kind = calendar::EventEdit::Kind::Remove;
    calendars.editEvent(std::move(*edit), std::move(done));
  }

  void read(CalendarService& calendars, const json& fields, std::function<void(std::string text)> done) {
    const auto edit = named(calendars, fields);
    if (!edit.has_value()) {
      done({});
      return;
    }
    calendars.readLocalEvent(*edit, [done = std::move(done)](std::optional<calendar::EventDraft> draft) {
      if (!draft.has_value()) {
        done({});
        return;
      }
      json out{
          {"title", draft->title},
          {"location", draft->location},
          {"notes", draft->notes},
          {"all_day", draft->allDay},
          {"start", timeText(draft->start, draft->allDay)},
          {"end", timeText(draft->end, draft->allDay)},
          {"time_zone", draft->timeZone},
          {"rule", draft->rule},
          {"reminder_minutes", nullptr},
      };
      if (draft->reminderLeadSeconds.has_value()) {
        json leads = json::array();
        for (const std::int32_t lead : *draft->reminderLeadSeconds) {
          leads.push_back(lead / 60);
        }
        out["reminder_minutes"] = std::move(leads);
      }
      done(jsonText(out));
    });
  }

  std::string failure(const calendar::EventEditResult& result) {
    switch (result.status) {
    case calendar::EditStatus::Done:
      return {};
    case calendar::EditStatus::NotFound:
      return "there is no such event in a calendar on this computer";
    case calendar::EditStatus::Invalid:
      return "the event ends before it starts, or its time zone or rule is not valid";
    case calendar::EditStatus::Unreadable:
      return "the event's file holds something that a change would lose";
    case calendar::EditStatus::RuleTooRich:
      return "the new day does not fit the repeat rule; change \"rule\" too";
    case calendar::EditStatus::FileChanged:
      return "another program changed the event since";
    case calendar::EditStatus::FileError:
      return "the calendar's folder could not be written";
    case calendar::EditStatus::NoCalendar:
      return "calendars are turned off";
    case calendar::EditStatus::NothingToUndo:
      return "nothing to undo or redo";
    }
    return "unknown";
  }

} // namespace calendar_commands
