#include "agent/session_state.h"

#include <algorithm>

namespace andromeda::agent {

  std::optional<SessionState> advance(SessionState state, SessionEvent event) {
    switch (state) {
    case SessionState::Starting:
      switch (event) {
      case SessionEvent::Ready:
        return SessionState::Running;
      case SessionEvent::Freeze: // it has no app yet: nothing to keep
      case SessionEvent::End:
        return SessionState::Ending;
      case SessionEvent::Resume:
        return std::nullopt;
      }
      break;
    case SessionState::Running:
      switch (event) {
      case SessionEvent::Freeze:
        return SessionState::Frozen;
      case SessionEvent::End:
        return SessionState::Ending;
      case SessionEvent::Ready:
      case SessionEvent::Resume:
        return std::nullopt;
      }
      break;
    case SessionState::Frozen:
      switch (event) {
      case SessionEvent::Resume:
        return SessionState::Running;
      case SessionEvent::End:
        return SessionState::Ending;
      case SessionEvent::Ready:
      case SessionEvent::Freeze:
        return std::nullopt;
      }
      break;
    case SessionState::Ending:
      return std::nullopt;
    }
    return std::nullopt;
  }

  SessionEvent stopKeyEvent(std::span<const SessionState> sessions) {
    const bool acting = std::ranges::any_of(sessions, [](SessionState state) {
      return state == SessionState::Starting || state == SessionState::Running;
    });
    return acting ? SessionEvent::Freeze : SessionEvent::End;
  }

  std::string_view stateName(SessionState state) {
    switch (state) {
    case SessionState::Starting:
      return "starting";
    case SessionState::Running:
      return "running";
    case SessionState::Frozen:
      return "frozen";
    case SessionState::Ending:
      return "ending";
    }
    return "";
  }

} // namespace andromeda::agent
