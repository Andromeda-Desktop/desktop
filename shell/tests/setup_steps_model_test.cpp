// The runner of a kept setup's steps: nothing runs that the user did not start, one action at a time, and it never
// asks the helper for a change of a step that the helper refuses, in any order of answers, shell restarts and new
// setups.

#include "shell/setup/setup_steps_model.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <algorithm>
#include <optional>
#include <random>
#include <vector>

namespace {

  using setup::ActionEnd;
  using setup::RunnerEffect;
  using setup::RunnerState;
  using setup::Step;
  using setup::StepId;
  using setup::StepList;
  using setup::StepPhase;
  using setup::StepsModel;
  using Kind = RunnerEffect::Kind;

  Step step(StepId id, StepPhase phase = StepPhase::Waiting) { return {.id = id, .phase = phase, .now = "x"}; }

  StepList list(std::vector<Step> steps, std::int64_t number = 1) { return {.number = number, .steps = std::move(steps)}; }

  // The helper's rule for a step.
  bool allowed(StepPhase from, StepPhase to) {
    switch (from) {
    case StepPhase::Waiting:
      return to == StepPhase::Running || to == StepPhase::Skipped;
    case StepPhase::Running:
      return to == StepPhase::Done || to == StepPhase::Failed;
    case StepPhase::Failed:
      return to == StepPhase::Running || to == StepPhase::Skipped;
    case StepPhase::Done:
    case StepPhase::Skipped:
      return false;
    }
    return false;
  }

  // One list per setup, as the helper keeps them.
  struct Helper {
    StepList held;
    std::vector<StepList> older;

    void keep(StepList next) {
      older.push_back(std::exchange(held, std::move(next)));
    }

    StepList set(StepId id, StepPhase to, const std::string& message) { return set(held.number, id, to, message); }

    StepList& of(std::int64_t number) {
      const auto older_it = std::ranges::find(older, number, &StepList::number);
      StepList& steps = number == held.number ? held : *older_it;
      TEST_CHECK(steps.number == number);
      return steps;
    }

    StepList set(std::int64_t number, StepId id, StepPhase to, const std::string& message) {
      StepList& steps = of(number);
      const auto it = std::ranges::find(steps.steps, id, &Step::id);
      TEST_CHECK(it != steps.steps.end() && allowed(it->phase, to));
      it->phase = to;
      it->message = message;
      return steps;
    }
  };

  const ActionEnd kDone{};
  const ActionEnd kAsks{.kind = ActionEnd::Kind::Asks, .message = {}};
  ActionEnd failed() { return {.kind = ActionEnd::Kind::Failed, .message = "no network"}; }

  void aKeptSetupRunsItsStepsInOrder() {
    Helper helper{list({step(StepId::Language), step(StepId::Packages), step(StepId::ByHand)})};
    StepsModel model;
    RunnerEffect effect = model.took(helper.held);
    TEST_CHECK(effect.kind == Kind::Mark && effect.id == StepId::Language);
    for (const StepId id : {StepId::Language, StepId::Packages}) {
      TEST_CHECK(effect.kind == Kind::Mark && effect.id == id && model.state() == RunnerState::Marking);
      effect = model.marked(helper.set(id, StepPhase::Running, {}));
      TEST_CHECK(effect.kind == Kind::Run && effect.id == id);
      TEST_CHECK(model.installing() == (id == StepId::Packages));
      effect = model.finished(model.ticket(), kDone);
      TEST_CHECK(effect.kind == Kind::Record && effect.to == StepPhase::Done);
      effect = model.recorded(helper.set(id, effect.to, effect.message));
    }
    TEST_CHECK(effect.kind == Kind::None && model.state() == RunnerState::ByHand);
    TEST_CHECK(model.takeStopped() && !model.takeStopped());
    effect = model.skip();
    TEST_CHECK(effect.kind == Kind::Record && effect.to == StepPhase::Skipped);
    TEST_CHECK(model.recorded(helper.set(effect.id, effect.to, {})).kind == Kind::Read);
    TEST_CHECK(model.state() == RunnerState::Idle);
  }

  void openStepsAreOfferedAndWaitForTheUser() {
    // After a restart of the shell an install may still be marked as running.
    Helper helper{list({step(StepId::Language, StepPhase::Done), step(StepId::Packages, StepPhase::Running)})};
    StepsModel model;
    TEST_CHECK(model.read(helper.held).kind == Kind::None && model.state() == RunnerState::Offered);
    TEST_CHECK(!model.takeStopped() && !model.installing());
    const RunnerEffect effect = model.start();
    TEST_CHECK(effect.kind == Kind::Run && effect.id == StepId::Packages);
    TEST_CHECK(model.start().kind == Kind::None); // no second runner
  }

  void aFailedStepIsTriedAgainOrSkipped() {
    Helper helper{list({step(StepId::Timezone), step(StepId::Flatpak)})};
    StepsModel model;
    TEST_CHECK(model.took(helper.held).kind == Kind::Mark);
    TEST_CHECK(model.marked(helper.set(StepId::Timezone, StepPhase::Running, {})).kind == Kind::Run);
    const LatestRequest::Ticket first = model.ticket();
    RunnerEffect effect = model.finished(first, failed());
    TEST_CHECK(effect.to == StepPhase::Failed && effect.message == "no network");
    TEST_CHECK(model.recorded(helper.set(effect.id, effect.to, effect.message)).kind == Kind::None);
    TEST_CHECK(model.state() == RunnerState::Failed && model.takeStopped());

    TEST_CHECK(model.start().kind == Kind::Mark);
    TEST_CHECK(model.marked(helper.set(StepId::Timezone, StepPhase::Running, {})).kind == Kind::Run);
    // The first try answers late.
    TEST_CHECK(model.finished(first, kDone).kind == Kind::None && model.state() == RunnerState::Working);
    effect = model.finished(model.ticket(), failed());
    TEST_CHECK(model.recorded(helper.set(effect.id, effect.to, effect.message)).kind == Kind::None);
    effect = model.skip();
    TEST_CHECK(effect.to == StepPhase::Skipped);
    // The run goes on with the next step.
    effect = model.recorded(helper.set(effect.id, effect.to, {}));
    TEST_CHECK(effect.kind == Kind::Mark && effect.id == StepId::Flatpak);
  }

  void skippingAQuestionFailsTheStepFirst() {
    Helper helper{list({step(StepId::Packages)})};
    StepsModel model;
    TEST_CHECK(model.took(helper.held).kind == Kind::Mark);
    TEST_CHECK(model.marked(helper.set(StepId::Packages, StepPhase::Running, {})).kind == Kind::Run);
    TEST_CHECK(model.finished(model.ticket(), kAsks).kind == Kind::None);
    TEST_CHECK(model.state() == RunnerState::Asking && !model.installing() && model.takeStopped());
    RunnerEffect effect = model.skip();
    TEST_CHECK(effect.to == StepPhase::Failed);
    effect = model.recorded(helper.set(effect.id, effect.to, effect.message));
    TEST_CHECK(effect.kind == Kind::Record && effect.to == StepPhase::Skipped);
    TEST_CHECK(model.recorded(helper.set(effect.id, effect.to, {})).kind == Kind::Read);
  }

  void aQuestionIsAnsweredHereOrElsewhere() {
    Helper helper{list({step(StepId::Packages)})};
    StepsModel model;
    static_cast<void>(model.took(helper.held));
    static_cast<void>(model.marked(helper.set(StepId::Packages, StepPhase::Running, {})));
    static_cast<void>(model.finished(model.ticket(), kAsks));
    TEST_CHECK(model.accept().kind == Kind::Answer && model.state() == RunnerState::Working);
    static_cast<void>(model.finished(model.ticket(), kAsks));
    model.resumed(model.ticket());
    TEST_CHECK(model.state() == RunnerState::Working && model.accept().kind == Kind::None);
  }

  void aLostAnswerIsReadAgainBeforeTheNextChange() {
    Helper helper{list({step(StepId::Language)})};
    StepsModel model;
    static_cast<void>(model.took(helper.held));
    const StepList applied = helper.set(StepId::Language, StepPhase::Running, {});
    RunnerEffect effect = model.marked(std::unexpected(setup::Error{"timeout", "no answer", ""}));
    TEST_CHECK(effect.kind == Kind::Resync && model.state() == RunnerState::Failed);
    TEST_CHECK(model.skip().kind == Kind::None && model.start().kind == Kind::None);
    TEST_CHECK(model.resynced(applied).kind == Kind::None && model.helperError().has_value());
    // The helper took the change, so trying again runs without asking for it twice.
    TEST_CHECK(model.start().kind == Kind::Run);
  }

  void onlyTheFlatpakStepCanBeCancelled() {
    for (const StepId id : {StepId::Packages, StepId::Flatpak}) {
      Helper helper{list({step(id)})};
      StepsModel model;
      static_cast<void>(model.took(helper.held));
      static_cast<void>(model.marked(helper.set(id, StepPhase::Running, {})));
      const RunnerEffect effect = model.cancel();
      if (id == StepId::Packages) {
        TEST_CHECK(effect.kind == Kind::None && model.state() == RunnerState::Working);
        continue;
      }
      TEST_CHECK(effect.to == StepPhase::Failed && effect.message == setup::kStoppedMessage);
      TEST_CHECK(model.recorded(helper.set(id, effect.to, effect.message)).kind == Kind::None);
      TEST_CHECK(model.state() == RunnerState::Failed);
    }
  }

  void anotherSetupStopsTheRunAndItsStepsTakeOver() {
    Helper helper{list({step(StepId::Language), step(StepId::Timezone)})};
    StepsModel model;
    static_cast<void>(model.took(helper.held));
    static_cast<void>(model.marked(helper.set(StepId::Language, StepPhase::Running, {})));
    TEST_CHECK(model.hold().kind == Kind::None);
    model.release();
    // The step on its way ends; nothing else of the old setup starts.
    RunnerEffect effect = model.finished(model.ticket(), kDone);
    TEST_CHECK(model.recorded(helper.set(effect.id, effect.to, {})).kind == Kind::None);
    TEST_CHECK(model.state() == RunnerState::Offered);

    TEST_CHECK(model.start().kind == Kind::Mark);
    // A keep while a step is on its way waits for it.
    TEST_CHECK(model.took(list({step(StepId::Flatpak)}, 2)).kind == Kind::None);
    static_cast<void>(model.marked(helper.set(StepId::Timezone, StepPhase::Running, {})));
    effect = model.finished(model.ticket(), kDone);
    effect = model.recorded(helper.set(effect.id, effect.to, {}));
    TEST_CHECK(effect.kind == Kind::Mark && effect.id == StepId::Flatpak && model.list().number == 2);
  }

  void theMessageDecidesTheWords() {
    using setup::StepProblem;
    TEST_CHECK(setup::stepProblem("org.freedesktop.PolicyKit1.Error.Cancelled: x") == StepProblem::SignIn);
    TEST_CHECK(setup::stepProblem("error: Could not resolve host: dl.flathub.org") == StepProblem::NoInternet);
    TEST_CHECK(setup::stepProblem("org.freedesktop.DBus.Error.Failed: an update already runs") == StepProblem::Busy);
    TEST_CHECK(setup::stepProblem("not enough free disk space") == StepProblem::DiskFull);
    TEST_CHECK(setup::stepProblem("not found: a, b") == StepProblem::NotFound);
    TEST_CHECK(setup::stepProblem("unread Arch news: x") == StepProblem::News);
    TEST_CHECK(
        setup::stepProblem("org.freedesktop.DBus.Error.InvalidArgs: Specified locale is not installed: de_DE.UTF-8")
        == StepProblem::NotAvailable
    );
  }

  void anyOrderOfEventsKeepsTheRules() {
    std::mt19937 rng(11);
    const auto pick = [&rng](unsigned count) { return static_cast<unsigned>(rng() % count); };
    constexpr StepId kIds[] = {
        StepId::Language, StepId::Timezone, StepId::Packages, StepId::Flatpak, StepId::ByHand
    };
    for (int sequence = 0; sequence < 4000; ++sequence) {
      Helper helper;
      std::int64_t number = 0;
      StepsModel model;
      std::optional<StepList> reply; // of the helper, still on its way
      std::optional<StepList> reread;
      std::vector<LatestRequest::Ticket> tickets;
      bool acting = false;  // an action runs
      bool started = false; // the user started a run: a keep, Continue or Try again
      bool held = false;
      for (int turn = 0; turn < 80; ++turn) {
        RunnerEffect effect;
        const RunnerState before = model.state();
        switch (pick(12)) {
        case 0: {
          std::vector<Step> steps;
          for (const StepId id : kIds) {
            if (pick(3) == 0) {
              steps.push_back(step(id));
            }
          }
          // A keep comes after the apply has ended.
          held = false;
          model.release();
          helper.keep(list(std::move(steps), ++number));
          started = true;
          effect = model.took(helper.held);
          break;
        }
        case 1:
          effect = model.read(
              std::ranges::any_of(helper.held.steps, &Step::open) ? std::optional(helper.held) : std::nullopt
          );
          break;
        case 2:
          started = started || before == RunnerState::Offered || before == RunnerState::Failed;
          effect = model.start();
          break;
        case 3:
          effect = model.skip();
          break;
        case 4:
          effect = model.cancel();
          break;
        case 5:
          effect = model.accept();
          break;
        case 6:
          held = true;
          effect = model.hold();
          break;
        case 7:
          held = false;
          model.release();
          break;
        case 8:
        case 9:
          if (reply.has_value()) {
            const bool broken = pick(12) == 0;
            auto answer = broken ? setup::Result<StepList>(std::unexpected(setup::Error{"timeout", "no", ""}))
                                 : setup::Result<StepList>(*reply);
            reply.reset();
            effect = before == RunnerState::Marking ? model.marked(std::move(answer))
                                                    : model.recorded(std::move(answer));
          } else if (reread.has_value()) {
            effect = model.resynced(*std::exchange(reread, std::nullopt));
          }
          break;
        case 10:
          if (!tickets.empty()) {
            const LatestRequest::Ticket ticket = pick(4) == 0 ? tickets[pick(tickets.size())] : tickets.back();
            const unsigned end = pick(3);
            effect = model.finished(ticket, end == 0 ? kDone : end == 1 ? failed() : kAsks);
          }
          break;
        default:
          if (pick(4) == 0) {
            // The shell restarts: its calls are gone, the helper keeps the list.
            model = StepsModel{};
            reply.reset();
            reread.reset();
            tickets.clear();
            acting = false;
            started = false;
            held = false;
          }
          break;
        }

        if (effect.kind == Kind::Mark || effect.kind == Kind::Run) {
          TEST_CHECK(started && !held && !acting);
        }
        switch (effect.kind) {
        case Kind::Mark:
          TEST_CHECK(!reply.has_value());
          reply = helper.set(model.list().number, effect.id, StepPhase::Running, {});
          break;
        case Kind::Run:
          acting = true;
          tickets.push_back(model.ticket());
          break;
        case Kind::Record:
          TEST_CHECK(!reply.has_value());
          acting = false;
          reply = helper.set(model.list().number, effect.id, effect.to, effect.message);
          break;
        case Kind::Answer:
          TEST_CHECK(acting);
          break;
        case Kind::Resync:
          reread = helper.of(model.list().number);
          break;
        case Kind::None:
        case Kind::Read:
          break;
        }
        if (model.state() == RunnerState::Idle || model.state() == RunnerState::Failed
            || model.state() == RunnerState::ByHand || model.state() == RunnerState::Offered) {
          acting = false;
        }
        TEST_CHECK(model.state() == RunnerState::Idle || model.current() != nullptr);
      }
    }
  }

} // namespace

TEST_MAIN(setup_steps_model) {
  aKeptSetupRunsItsStepsInOrder();
  openStepsAreOfferedAndWaitForTheUser();
  aFailedStepIsTriedAgainOrSkipped();
  skippingAQuestionFailsTheStepFirst();
  aQuestionIsAnsweredHereOrElsewhere();
  aLostAnswerIsReadAgainBeforeTheNextChange();
  onlyTheFlatpakStepCanBeCancelled();
  anotherSetupStopsTheRunAndItsStepsTakeOver();
  theMessageDecidesTheWords();
  anyOrderOfEventsKeepsTheRules();
  return 0;
}
