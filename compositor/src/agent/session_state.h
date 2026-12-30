#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace andromeda::agent {

  // An agent session in the user's compositor. Its owner forgets it once its process has exited, from any state.
  enum class SessionState : std::uint8_t {
    Starting,
    Running,
    Frozen, // by the stop key: its process is stopped, so no agent input reaches any app
    Ending,
  };

  enum class SessionEvent : std::uint8_t { Ready, Freeze, Resume, End };

  // The state after `event`; nullopt when the event does not apply in `state`.
  [[nodiscard]] std::optional<SessionState> advance(SessionState state, SessionEvent event);

  // What a press of the stop key does to every session: freeze while one can still act, else end them.
  [[nodiscard]] SessionEvent stopKeyEvent(std::span<const SessionState> sessions);

  [[nodiscard]] std::string_view stateName(SessionState state);

} // namespace andromeda::agent
