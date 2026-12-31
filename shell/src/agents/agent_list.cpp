#include "agents/agent_list.h"

#include <algorithm>
#include <array>
#include <nlohmann/json.hpp>
#include <utility>

namespace agents {

  namespace {

    constexpr std::array<std::pair<std::string_view, State>, 6> kStates{{
        {"none", State::None},
        {"asking", State::Asking},
        {"running", State::Running},
        {"paused", State::Paused},
        {"taken", State::Taken},
        {"refused", State::Refused},
    }};
    constexpr std::array<std::pair<std::string_view, Scope>, 3> kScopes{{
        {"separate", Scope::Separate},
        {"windows", Scope::Windows},
        {"all", Scope::All},
    }};

    template <typename T, std::size_t N>
    std::optional<T> named(const std::array<std::pair<std::string_view, T>, N>& names, std::string_view name) {
      const auto it = std::ranges::find(names, name, &std::pair<std::string_view, T>::first);
      return it == names.end() ? std::nullopt : std::optional(it->second);
    }

    bool active(State state) { return state == State::Running || state == State::Paused || state == State::Taken; }

    std::string text(const nlohmann::json& object, const char* key) {
      const auto it = object.find(key);
      return it != object.end() && it->is_string() ? it->get<std::string>() : std::string();
    }

    std::optional<Agent> parseAgent(const nlohmann::json& item, std::chrono::steady_clock::time_point now) {
      if (!item.is_object()) {
        return std::nullopt;
      }
      const std::optional<State> state = named(kStates, text(item, "state"));
      Agent agent{
          .id = text(item, "id"),
          .name = text(item, "name"),
          .program = text(item, "program"),
          .cwd = text(item, "cwd"),
          .reason = text(item, "reason"),
          .app = text(item, "app"),
          .display = text(item, "display"),
      };
      if (!state.has_value() || agent.id.empty()) {
        return std::nullopt;
      }
      agent.state = *state;
      if (active(agent.state)) {
        agent.scope = named(kScopes, text(item, "scope"));
        if (!agent.scope.has_value()) {
          return std::nullopt;
        }
        if (const auto since = item.find("since_ms"); since != item.end() && since->is_number_unsigned()) {
          agent.since = now - std::chrono::milliseconds(since->get<std::uint32_t>());
        }
      }
      return agent;
    }

  } // namespace

  const Agent* List::asking() const {
    const auto it = std::ranges::find(agents, State::Asking, &Agent::state);
    return it == agents.end() ? nullptr : &*it;
  }

  std::vector<const Agent*> List::active() const {
    std::vector<const Agent*> found;
    for (const Agent& agent : agents) {
      if (agents::active(agent.state)) {
        found.push_back(&agent);
      }
    }
    return found;
  }

  const Agent* List::find(std::string_view id) const {
    const auto it = std::ranges::find(agents, id, &Agent::id);
    return it == agents.end() ? nullptr : &*it;
  }

  std::optional<List> parseList(std::string_view line, std::chrono::steady_clock::time_point now) {
    const nlohmann::json value = nlohmann::json::parse(line, nullptr, false);
    if (!value.is_object() || !value.contains("agents") || !value["agents"].is_array()) {
      return std::nullopt;
    }
    List list;
    for (const nlohmann::json& item : value["agents"]) {
      if (std::optional<Agent> agent = parseAgent(item, now)) {
        list.agents.push_back(std::move(*agent));
      }
    }
    if (const auto windows = value.find("windows"); windows != value.end() && windows->is_array()) {
      for (const nlohmann::json& item : *windows) {
        if (Window window{.id = text(item, "id"), .app = text(item, "app_id"), .title = text(item, "title")};
            !window.id.empty()) {
          list.windows.push_back(std::move(window));
        }
      }
    }
    return list;
  }

  std::string_view scopeName(Scope scope) {
    return std::ranges::find(kScopes, scope, &std::pair<std::string_view, Scope>::second)->first;
  }

  std::optional<Scope> scopeFromName(std::string_view name) { return named(kScopes, name); }

} // namespace agents
