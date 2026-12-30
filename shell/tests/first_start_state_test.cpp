#include "shell/setup_wizard/first_start_state.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <array>
#include <set>
#include <utility>

namespace {

  using first_start::Action;
  using first_start::Event;
  using first_start::State;
  using first_start::transition;

  struct Row {
    State from;
    Event event;
    State to;
    Action action;
  };

  constexpr std::array kTable{
      Row{State::Shown, Event::CardOpened, State::Shown, Action::None},
      Row{State::Shown, Event::AccessibilityPressed, State::Aside, Action::OpenSettings},
      Row{State::Shown, Event::SettingsGone, State::Shown, Action::None},
      Row{State::Shown, Event::PromptShown, State::Prompted, Action::None},
      Row{State::Shown, Event::PromptGone, State::Shown, Action::None},
      Row{State::Shown, Event::Finished, State::Done, Action::RecordFinished},
      Row{State::Shown, Event::CardClosed, State::Done, Action::RecordFinished},

      Row{State::Aside, Event::CardOpened, State::Shown, Action::None},
      Row{State::Aside, Event::AccessibilityPressed, State::Aside, Action::None},
      Row{State::Aside, Event::SettingsGone, State::Aside, Action::ShowCard},
      Row{State::Aside, Event::PromptShown, State::Aside, Action::None},
      Row{State::Aside, Event::PromptGone, State::Aside, Action::None},
      Row{State::Aside, Event::Finished, State::Done, Action::RecordFinished},
      Row{State::Aside, Event::CardClosed, State::Aside, Action::None},

      Row{State::Prompted, Event::CardOpened, State::Shown, Action::None},
      Row{State::Prompted, Event::AccessibilityPressed, State::Prompted, Action::None},
      Row{State::Prompted, Event::SettingsGone, State::Prompted, Action::None},
      Row{State::Prompted, Event::PromptShown, State::Prompted, Action::None},
      Row{State::Prompted, Event::PromptGone, State::Prompted, Action::ShowCard},
      Row{State::Prompted, Event::Finished, State::Done, Action::RecordFinished},
      Row{State::Prompted, Event::CardClosed, State::Prompted, Action::None},

      Row{State::Done, Event::CardOpened, State::Shown, Action::None},
      Row{State::Done, Event::AccessibilityPressed, State::Done, Action::None},
      Row{State::Done, Event::SettingsGone, State::Done, Action::None},
      Row{State::Done, Event::PromptShown, State::Done, Action::None},
      Row{State::Done, Event::PromptGone, State::Done, Action::None},
      Row{State::Done, Event::Finished, State::Done, Action::None},
      Row{State::Done, Event::CardClosed, State::Done, Action::None},
  };

  void everyStateAndEventPair() {
    std::set<std::pair<State, Event>> seen;
    for (const Row& row : kTable) {
      seen.emplace(row.from, row.event);
      const auto step = transition(row.from, row.event);
      TEST_CHECK(step.state == row.to);
      TEST_CHECK(step.action == row.action);
    }
    TEST_CHECK(seen.size() == 4 * 7);
  }

} // namespace

TEST_MAIN(first_start_state) {
  everyStateAndEventPair();
  return 0;
}
