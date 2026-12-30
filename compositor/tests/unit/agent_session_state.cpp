#include "agent/session_state.h"

#include "check.h"

#include <array>
#include <optional>
#include <vector>

using andromeda::agent::advance;
using andromeda::agent::SessionEvent;
using andromeda::agent::SessionState;
using andromeda::agent::stopKeyEvent;

namespace {

  constexpr std::array kStates{
      SessionState::Starting, SessionState::Running, SessionState::Frozen, SessionState::Ending
  };
  constexpr std::array kEvents{SessionEvent::Ready, SessionEvent::Freeze, SessionEvent::Resume, SessionEvent::End};

  bool acts(SessionState state) { return state == SessionState::Starting || state == SessionState::Running; }

  ANDROMEDA_TEST(everyPair) {
    using S = SessionState;
    constexpr std::optional<S> kNone;
    // Rows: state; columns: Ready, Freeze, Resume, End.
    const std::array<std::array<std::optional<S>, 4>, 4> expected{{
        {S::Running, S::Ending, kNone, S::Ending},
        {kNone, S::Frozen, kNone, S::Ending},
        {kNone, kNone, S::Running, S::Ending},
        {kNone, kNone, kNone, kNone},
    }};
    for (std::size_t state = 0; state < kStates.size(); ++state) {
      for (std::size_t event = 0; event < kEvents.size(); ++event) {
        CHECK(advance(kStates[state], kEvents[event]) == expected[state][event]);
      }
    }
  }

  // Every mix of up to three sessions: one press leaves none that can act, a second one ends them all.
  ANDROMEDA_TEST(stopKeyTwice) {
    const auto press = [](std::vector<SessionState>& sessions) {
      const SessionEvent event = stopKeyEvent(sessions);
      for (SessionState& state : sessions) {
        state = advance(state, event).value_or(state);
      }
    };
    for (const SessionState a : kStates) {
      for (const SessionState b : kStates) {
        for (const SessionState c : kStates) {
          std::vector<SessionState> sessions{a, b, c};
          press(sessions);
          CHECK(!acts(sessions[0]) && !acts(sessions[1]) && !acts(sessions[2]));
          press(sessions);
          CHECK(sessions == std::vector<SessionState>(3, SessionState::Ending));
        }
      }
    }
  }

} // namespace

int main() { return RUN_TESTS(); }
