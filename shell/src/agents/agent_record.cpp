#include "agents/agent_record.h"

#include <algorithm>
#include <array>
#include <nlohmann/json.hpp>
#include <utility>

namespace agents {

  namespace {

    constexpr std::array<std::pair<const char*, Step::Input::Kind>, 6> kInputs{{
        {"type", Step::Input::Kind::Type},
        {"press", Step::Input::Kind::Press},
        {"click", Step::Input::Kind::Click},
        {"scroll", Step::Input::Kind::Scroll},
        {"drag", Step::Input::Kind::Drag},
        {"move", Step::Input::Kind::Move},
    }};

    // The value of a reply that went well.
    std::optional<nlohmann::json> valueOf(std::string_view reply) {
      nlohmann::json line = nlohmann::json::parse(reply, nullptr, false);
      if (!line.is_object() || !line.contains("ok") || line["ok"] != true) {
        return std::nullopt;
      }
      return line.contains("value") ? std::optional(std::move(line["value"])) : std::optional<nlohmann::json>(nullptr);
    }

    std::string text(const nlohmann::json& object, const char* key) {
      const auto it = object.find(key);
      return it != object.end() && it->is_string() ? it->get<std::string>() : std::string();
    }

    std::int64_t number(const nlohmann::json& object, const char* key) {
      const auto it = object.find(key);
      return it != object.end() && it->is_number_integer() ? it->get<std::int64_t>() : 0;
    }

    bool flag(const nlohmann::json& object, const char* key) {
      const auto it = object.find(key);
      return it != object.end() && *it == true;
    }

    const nlohmann::json& list(const nlohmann::json& object, const char* key) {
      static const nlohmann::json kNone = nlohmann::json::array();
      const auto it = object.find(key);
      return it != object.end() && it->is_array() ? *it : kNone;
    }

    std::optional<Session> sessionOf(const nlohmann::json& item) {
      if (!item.is_object() || text(item, "session").empty()) {
        return std::nullopt;
      }
      Session session{
          .id = text(item, "session"),
          .name = text(item, "name"),
          .scope = scopeFromName(text(item, "scope")),
          .picture = text(item, "picture"),
          .startedMs = number(item, "started_ms"),
          .endedMs = number(item, "ended_ms"),
          .live = flag(item, "live"),
      };
      if (session.live) {
        session.endedMs = 0;
      }
      for (const nlohmann::json& app : list(item, "apps")) {
        if (app.is_string()) {
          session.apps.push_back(app.get<std::string>());
        }
      }
      return session;
    }

    std::optional<Step> stepOf(const nlohmann::json& item) {
      if (!item.is_object()) {
        return std::nullopt;
      }
      Step step{
          .atMs = number(item, "at_ms"),
          .action = text(item, "action"),
          .app = text(item, "app"),
          .title = text(item, "title"),
          .command = text(item, "command"),
          .before = text(item, "before"),
          .after = text(item, "after"),
          .last = flag(item, "last"),
      };
      const std::string result = text(item, "result");
      step.result = result == "done" ? Step::Result::Done
          : result == "interrupted"  ? Step::Result::Interrupted
                                     : Step::Result::Failed;
      for (const nlohmann::json& input : list(item, "steps")) {
        for (const auto& [key, kind] : kInputs) {
          if (input.is_object() && input.contains(key)) {
            const auto times = static_cast<std::size_t>(std::max<std::int64_t>(1, number(input, "count")));
            const std::int64_t letters = kind == Step::Input::Kind::Type ? number(input, "type") : 0;
            step.inputs.push_back(
                {.kind = kind,
                 .keys = text(input, "press"),
                 .letters = static_cast<std::size_t>(std::max<std::int64_t>(0, letters)) * times,
                 .times = times}
            );
            break;
          }
        }
      }
      // The rest was not sent: a menu or dialog came in between, or it was refused.
      const std::int64_t done = item.contains("done") ? number(item, "done")
          : step.result == Step::Result::Failed       ? 0
                                                      : std::ssize(step.inputs);
      if (done >= 0 && done < std::ssize(step.inputs)) {
        step.inputs.resize(static_cast<std::size_t>(done));
      }
      return step;
    }

  } // namespace

  std::optional<Rules> parseRules(std::string_view reply) {
    const auto value = valueOf(reply);
    if (!value || !value->is_object() || !value->contains("may_ask")) {
      return std::nullopt;
    }
    Rules rules{.mayAsk = flag(*value, "may_ask"), .stopWhenLocked = flag(*value, "stop_when_locked")};
    for (const nlohmann::json& item : list(*value, "programs")) {
      if (item.is_object() && !text(item, "program").empty()) {
        rules.programs.push_back({.path = text(item, "program"), .name = text(item, "name")});
      }
    }
    return rules;
  }

  std::optional<History> parseHistory(std::string_view reply) {
    const auto value = valueOf(reply);
    if (!value || !value->is_object() || !value->contains("sessions")) {
      return std::nullopt;
    }
    History history{.failed = flag(*value, "failed")};
    for (const nlohmann::json& item : list(*value, "sessions")) {
      if (auto session = sessionOf(item)) {
        history.sessions.push_back(std::move(*session));
      }
    }
    return history;
  }

  std::optional<SessionSteps> parseSession(std::string_view reply) {
    const auto value = valueOf(reply);
    auto session = value ? sessionOf(*value) : std::nullopt;
    if (!session) {
      return std::nullopt;
    }
    SessionSteps out{.session = std::move(*session)};
    for (const nlohmann::json& item : list(*value, "steps")) {
      if (auto step = stepOf(item)) {
        out.steps.push_back(std::move(*step));
      }
    }
    return out;
  }

  bool accepted(std::string_view reply) { return valueOf(reply).has_value(); }

  bool notFound(std::string_view reply) {
    const nlohmann::json line = nlohmann::json::parse(reply, nullptr, false);
    return line.is_object()
        && line.contains("error")
        && line["error"].is_object()
        && text(line["error"], "code") == "not_found";
  }

} // namespace agents
