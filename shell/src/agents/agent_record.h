#pragma once

#include "agents/agent_list.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// What Settings shows of the agent service: the user's rules and what each agent did in the last seven days.
namespace agents {

  struct Rules {
    struct Program {
      std::string path;
      std::string name;

      bool operator==(const Program&) const = default;
    };

    bool mayAsk = true;
    bool stopWhenLocked = false;
    std::vector<Program> programs; // get a desktop of their own without a question

    bool operator==(const Rules&) const = default;
  };

  // One time that an agent had access.
  struct Session {
    std::string id;
    std::string name;
    std::optional<Scope> scope; // empty for one this shell does not know
    std::vector<std::string> apps;
    std::string picture; // a file; empty for none
    std::int64_t startedMs = 0;
    std::int64_t endedMs = 0; // 0 while live
    bool live = false;

    bool operator==(const Session&) const = default;
  };

  struct History {
    std::vector<Session> sessions; // the newest first
    bool failed = false;           // the service could not write some of it

    bool operator==(const History&) const = default;
  };

  // One thing it did.
  struct Step {
    enum class Result : std::uint8_t { Done, Failed, Interrupted };
    struct Input {
      enum class Kind : std::uint8_t { Click, Move, Scroll, Drag, Press, Type };

      Kind kind = Kind::Click;
      std::string keys;        // of Press
      std::size_t letters = 0; // of Type: the text itself is not kept
      std::size_t times = 1;   // of Click and Press

      bool operator==(const Input&) const = default;
    };

    std::int64_t atMs = 0;
    std::string action;
    std::string app;
    std::string title;
    std::string command; // the program it opened
    std::string before;  // picture files; empty for none
    std::string after;
    std::vector<Input> inputs;
    Result result = Result::Done;
    bool last = false; // the service keeps no more of this session

    bool operator==(const Step&) const = default;
  };

  struct SessionSteps {
    Session session;
    std::vector<Step> steps;

    bool operator==(const SessionSteps&) const = default;
  };

  // Each takes the service's reply line; nothing for a refusal or another shape.
  [[nodiscard]] std::optional<Rules> parseRules(std::string_view reply);
  [[nodiscard]] std::optional<History> parseHistory(std::string_view reply);
  [[nodiscard]] std::optional<SessionSteps> parseSession(std::string_view reply);
  [[nodiscard]] bool accepted(std::string_view reply);
  [[nodiscard]] bool notFound(std::string_view reply);

} // namespace agents
