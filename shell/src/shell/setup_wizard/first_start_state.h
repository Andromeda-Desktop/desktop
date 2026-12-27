#pragma once

#include <cstdint>

namespace first_start {

  // Where the first start's card is. Aside: it left the screen for Settings and is not finished. Prompted: a password
  // prompt took its place, and it is not finished either.
  enum class State : std::uint8_t { Shown, Aside, Prompted, Done };

  // Finished: Skip, Done or Escape on the card. CardClosed: the card left the screen, whatever closed it. PromptGone:
  // the prompt was answered or cancelled and nothing else is in the card's place.
  enum class Event : std::uint8_t {
    CardOpened,
    AccessibilityPressed,
    SettingsGone,
    PromptShown,
    PromptGone,
    Finished,
    CardClosed,
  };

  enum class Action : std::uint8_t { None, OpenSettings, ShowCard, RecordFinished };

  struct Step {
    State state;
    Action action;
  };

  [[nodiscard]] constexpr Step transition(State from, Event event) noexcept {
    switch (event) {
    case Event::CardOpened:
      return {State::Shown, Action::None};
    case Event::AccessibilityPressed:
      return from == State::Shown ? Step{State::Aside, Action::OpenSettings} : Step{from, Action::None};
    case Event::SettingsGone:
      // Stays Aside until the card is on screen again: a close that lands before then is not a finish.
      return {from, from == State::Aside ? Action::ShowCard : Action::None};
    case Event::PromptShown:
      return {from == State::Shown ? State::Prompted : from, Action::None};
    case Event::PromptGone:
      return {from, from == State::Prompted ? Action::ShowCard : Action::None};
    case Event::Finished:
      return {State::Done, from == State::Done ? Action::None : Action::RecordFinished};
    case Event::CardClosed:
      return from == State::Shown ? Step{State::Done, Action::RecordFinished} : Step{from, Action::None};
    }
    return {from, Action::None};
  }

} // namespace first_start
