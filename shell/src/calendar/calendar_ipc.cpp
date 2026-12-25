#include "calendar/calendar_ipc.h"

#include "calendar/calendar_commands.h"
#include "calendar/calendar_service.h"
#include "calendar/local_events.h"
#include "cli/schema_msg.h"
#include "ipc/ipc_service.h"

#include <exception>
#include <format>
#include <memory>
#include <nlohmann/json.hpp>
#include <sstream>
#include <string>
#include <utility>

namespace {

  using nlohmann::json;

  using Reply = std::shared_ptr<IpcService::PendingReply>;

  // An edit ends on a worker: a socket caller waits for its result, a keybind (no reply) does not.
  calendar_commands::Done answerTo(Reply reply) {
    return [reply = std::move(reply)](const calendar::EventEditResult& result) {
      if (reply == nullptr) {
        return;
      }
      if (const std::string failure = calendar_commands::failure(result); !failure.empty()) {
        reply->send(std::format("error: {}\n", failure));
      } else {
        reply->send(result.id.empty() ? "ok\n" : std::format("ok: {}\n", result.id));
      }
    };
  }

  constexpr IpcService::HandlerOptions kHidden{.actionEditorVisibility = IpcService::ActionEditorVisibility::Hidden};

  using Edit = void (*)(CalendarService& calendars, const json& fields, calendar_commands::Done done);

  void bindEdit(IpcService& ipc, CalendarService& calendars, const noctalia::cli::Command& command, Edit edit) {
    ipc.bind(
        command,
        [&ipc, &calendars, edit](const std::string& args) -> std::string {
          Reply reply;
          try {
            const json fields = json::parse(args);
            if (!fields.is_object()) {
              return "error: expected a JSON object\n";
            }
            reply = ipc.takeReply();
            edit(calendars, fields, answerTo(reply));
            return "ok\n";
          } catch (const std::exception& e) {
            const std::string text = std::format("error: {}\n", e.what());
            if (reply != nullptr) {
              reply->send(text);
            }
            return text;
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
          std::string from;
          std::string to;
          in >> from >> to;
          return calendar_commands::events(calendars, from, to) + "\n";
        } catch (const std::exception& e) {
          return std::format("error: {}\n", e.what());
        }
      },
      kHidden
  );
  ipc.bind(
      msg::calendarList,
      [&calendars](const std::string&) -> std::string { return calendar_commands::localCalendars(calendars) + "\n"; },
      kHidden
  );
  bindEdit(ipc, calendars, msg::calendarAdd, calendar_commands::add);
  bindEdit(ipc, calendars, msg::calendarChange, calendar_commands::change);
  bindEdit(ipc, calendars, msg::calendarRemove, calendar_commands::remove);
  ipc.bind(
      msg::calendarUndo,
      [&ipc, &calendars](const std::string&) -> std::string {
        calendars.undoEdit(answerTo(ipc.takeReply()));
        return "ok\n";
      },
      kHidden
  );
  ipc.bind(
      msg::calendarRedo,
      [&ipc, &calendars](const std::string&) -> std::string {
        calendars.redoEdit(answerTo(ipc.takeReply()));
        return "ok\n";
      },
      kHidden
  );
}
