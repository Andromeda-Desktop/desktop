#include "calendar/calendar_ipc.h"

#include "calendar/calendar_service.h"
#include "calendar/calendar_types.h"
#include "calendar/local_events.h"
#include "cli/schema_msg.h"
#include "ipc/ipc_service.h"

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

  std::string answer(const calendar::EventEditResult& result) {
    switch (result.status) {
    case calendar::EditStatus::Done:
      return result.id.empty() ? "ok\n" : std::format("ok: {}\n", result.id);
    case calendar::EditStatus::NotFound:
      return "error: there is no such event in a calendar on this computer\n";
    case calendar::EditStatus::Invalid:
      return "error: the event ends before it starts, or its time zone or rule is not valid\n";
    case calendar::EditStatus::Unreadable:
      return "error: the event's file holds something that a change would lose\n";
    case calendar::EditStatus::RuleTooRich:
      return "error: the new day does not fit the repeat rule; change \"rule\" too\n";
    case calendar::EditStatus::FileChanged:
      return "error: another program changed the event since\n";
    case calendar::EditStatus::FileError:
      return "error: the calendar's folder could not be written\n";
    case calendar::EditStatus::NoCalendar:
      return "error: calendars are turned off\n";
    case calendar::EditStatus::NothingToUndo:
      return "error: nothing to undo or redo\n";
    }
    return "error: unknown\n";
  }

  // An edit ends on a worker: a socket caller waits for its result, a keybind does not.
  CalendarService::EditCallback replyWith(const IpcService& ipc) {
    return [reply = ipc.takeReply()](const calendar::EventEditResult& result) {
      if (reply != nullptr) {
        reply->send(answer(result));
      }
    };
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

  constexpr IpcService::HandlerOptions kHidden{.actionEditorVisibility = IpcService::ActionEditorVisibility::Hidden};

  using Command = std::function<std::string(const json& fields)>;

  void bindJson(IpcService& ipc, const noctalia::cli::Command& command, Command run) {
    ipc.bind(
        command,
        [run = std::move(run)](const std::string& args) -> std::string {
          try {
            const json fields = json::parse(args);
            return fields.is_object() ? run(fields) : "error: expected a JSON object\n";
          } catch (const std::exception& e) {
            return std::format("error: {}\n", e.what());
          }
        },
        kHidden
    );
  }

} // namespace

void registerCalendarIpc(IpcService& ipc, CalendarService& calendars) {
  namespace msg = noctalia::cli::msg;

  ipc.bind(
      msg::calendarEvents,
      [&calendars](const std::string& args) -> std::string {
        try {
          std::istringstream in{args};
          std::string fromText;
          std::string toText;
          in >> fromText >> toText;
          const local_seconds from =
              fromText.empty() ? floor<days>(localTime(system_clock::now())) : timeFrom(fromText);
          const local_seconds to = toText.empty() ? from + days{7} : timeFrom(toText);
          json out = json::array();
          for (const CalendarEvent& event : calendars.snapshot().events) {
            if (localTime(event.start) < to && (localTime(event.end) > from || localTime(event.start) >= from)) {
              out.push_back(eventJson(event));
            }
          }
          return out.dump() + "\n";
        } catch (const std::exception& e) {
          return std::format("error: {}\n", e.what());
        }
      },
      kHidden
  );

  ipc.bind(
      msg::calendarList,
      [&calendars](const std::string&) -> std::string {
        json out = json::array();
        for (const calendar::VdirCollection& local : calendars.localCalendars()) {
          out.push_back({{"name", local.name}, {"color", local.colorHex}, {"folder", local.path.string()}});
        }
        return out.dump() + "\n";
      },
      kHidden
  );

  bindJson(ipc, msg::calendarAdd, [&ipc, &calendars](const json& fields) -> std::string {
    calendar::EventDraft draft{.end = local_seconds{hours{1}}, .timeZone = localZone()};
    (void)fields.at("title");
    (void)fields.at("start");
    apply(fields, draft);
    calendars.addEvent(std::move(draft), fields.value("folder", std::string{}), replyWith(ipc));
    return "ok\n";
  });

  bindJson(ipc, msg::calendarChange, [&ipc, &calendars](const json& fields) -> std::string {
    auto edit = named(calendars, fields);
    if (!edit.has_value()) {
      return answer({.status = calendar::EditStatus::NotFound});
    }
    edit->kind = calendar::EventEdit::Kind::Change;
    calendar::EventDraft checked;
    apply(fields, checked); // refuses what cannot be read before anything starts
    auto done = replyWith(ipc);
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
    return "ok\n";
  });

  bindJson(ipc, msg::calendarRemove, [&ipc, &calendars](const json& fields) -> std::string {
    auto edit = named(calendars, fields);
    if (!edit.has_value()) {
      return answer({.status = calendar::EditStatus::NotFound});
    }
    edit->kind = calendar::EventEdit::Kind::Remove;
    calendars.editEvent(std::move(*edit), replyWith(ipc));
    return "ok\n";
  });

  ipc.bind(
      msg::calendarUndo,
      [&ipc, &calendars](const std::string&) -> std::string {
        calendars.undoEdit(replyWith(ipc));
        return "ok\n";
      },
      kHidden
  );

  ipc.bind(
      msg::calendarRedo,
      [&ipc, &calendars](const std::string&) -> std::string {
        calendars.redoEdit(replyWith(ipc));
        return "ok\n";
      },
      kHidden
  );
}
