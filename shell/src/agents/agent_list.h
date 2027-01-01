#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace agents {

  enum class State : std::uint8_t { None, Asking, Running, Paused, Taken, Refused }; // Taken: the user is in control
  enum class Scope : std::uint8_t { Separate, Windows, All };

  struct Agent {
    std::string id;
    std::string name;
    std::string program; // the program that runs it, such as a terminal's shell or an editor
    std::string cwd;
    std::string reason; // its own words
    std::string app;    // the app it last used; empty when unknown
    State state = State::None;
    std::string display;                                        // its own desktop, a Wayland display; empty for none
    std::optional<Scope> scope;                                 // while Running, Paused or Taken
    std::optional<std::chrono::steady_clock::time_point> since; // while Taken: when the user took over

    bool operator==(const Agent&) const = default;
  };

  // A window the user can pick.
  struct Window {
    std::string id;
    std::string app;
    std::string title;

    bool operator==(const Window&) const = default;
  };

  struct List {
    std::vector<Agent> agents;
    std::vector<Window> windows; // only while an agent asks

    // The question on screen: the oldest one.
    [[nodiscard]] const Agent* asking() const;
    // The agents that reach the desktop, or would if the user had not paused them or taken over.
    [[nodiscard]] std::vector<const Agent*> active() const;
    [[nodiscard]] const Agent* find(std::string_view id) const;
  };

  // One line of the agent service's stream; nothing for a line that is no list, such as the reply to an answer. An agent
  // with a state or scope this shell does not know is left out.
  [[nodiscard]] std::optional<List> parseList(std::string_view line, std::chrono::steady_clock::time_point now);

  [[nodiscard]] std::string_view scopeName(Scope scope);
  [[nodiscard]] std::optional<Scope> scopeFromName(std::string_view name);

} // namespace agents
