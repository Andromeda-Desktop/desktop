#pragma once

#include <chrono>
#include <cstdint>
#include <optional>

// Whose turn it is in one conversation with polkit-agent-helper-1. Every helper start (a new request, another
// identity, the retry after a wrong password) begins a fresh attempt, so nothing from the previous helper's answer
// (its deadline, the fact that it was answered) carries into the new one.
enum class PolkitHelperTurn : std::uint8_t {
  Starting,  // helper launched, no prompt yet
  Prompting, // a prompt is open and waits for the user
  Verifying, // an answer was sent; the helper must reply before the deadline
};

enum class PolkitHelperEvent : std::uint8_t { Prompt, Answer };

// nullopt: the event does not apply in this turn (an answer with no open prompt).
[[nodiscard]] constexpr std::optional<PolkitHelperTurn> nextPolkitHelperTurn(
    PolkitHelperTurn from, PolkitHelperEvent event
) {
  switch (event) {
  case PolkitHelperEvent::Prompt:
    return PolkitHelperTurn::Prompting;
  case PolkitHelperEvent::Answer:
    if (from == PolkitHelperTurn::Prompting) {
      return PolkitHelperTurn::Verifying;
    }
    return std::nullopt;
  }
  return std::nullopt;
}

struct PolkitHelperAttempt {
  using Clock = std::chrono::steady_clock;

  PolkitHelperTurn turn = PolkitHelperTurn::Starting;
  // A FAILURE before any answer would restart the helper in a loop; only an answered attempt retries.
  bool answered = false;
  // Meaningful only while Verifying.
  Clock::time_point answerDeadline{};

  void prompt() { turn = *nextPolkitHelperTurn(turn, PolkitHelperEvent::Prompt); }

  // False (and nothing changes) when no prompt is open.
  bool answer(Clock::time_point now, Clock::duration timeout) {
    const auto next = nextPolkitHelperTurn(turn, PolkitHelperEvent::Answer);
    if (!next) {
      return false;
    }
    turn = *next;
    answered = true;
    answerDeadline = now + timeout;
    return true;
  }

  [[nodiscard]] bool prompting() const { return turn == PolkitHelperTurn::Prompting; }

  // Until the helper replies to the sent answer; nullopt when no answer is outstanding.
  [[nodiscard]] std::optional<Clock::duration> answerTimeLeft(Clock::time_point now) const {
    if (turn != PolkitHelperTurn::Verifying) {
      return std::nullopt;
    }
    return answerDeadline > now ? answerDeadline - now : Clock::duration::zero();
  }
};
