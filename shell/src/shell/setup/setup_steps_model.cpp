#include "shell/setup/setup_steps_model.h"

#include "shell/settings/update_problem.h"

#include <algorithm>

namespace setup {

  StepProblem stepProblem(std::string_view message) {
    if (message == kStoppedMessage) {
      return StepProblem::Stopped;
    }
    if (message.starts_with(kNotFoundMessage)) {
      return StepProblem::NotFound;
    }
    if (message.contains("unread Arch news")) {
      return StepProblem::News;
    }
    if (message.contains("Specified locale is not installed") || message.contains("not supported on this system")
        || message.contains("flatpak could not start")) {
      return StepProblem::NotAvailable;
    }
    std::string_view name;
    if (const auto colon = message.find(": "); colon != std::string_view::npos && message.starts_with("org.")) {
      name = message.substr(0, colon);
      message.remove_prefix(colon + 2);
    }
    switch (settings::updateProblem(name, message)) {
    case settings::UpdateProblem::ServiceUnavailable:
      return StepProblem::Service;
    case settings::UpdateProblem::NoInternet:
      return StepProblem::NoInternet;
    case settings::UpdateProblem::ServerUnreachable:
      return StepProblem::Server;
    case settings::UpdateProblem::DiskFull:
      return StepProblem::DiskFull;
    case settings::UpdateProblem::Busy:
      return StepProblem::Busy;
    case settings::UpdateProblem::SignInCancelled:
      return StepProblem::SignIn;
    case settings::UpdateProblem::BadSignature:
      return StepProblem::Signature;
    case settings::UpdateProblem::Other:
      break;
    }
    return StepProblem::Other;
  }

  const Step* StepsModel::current() const {
    if (!m_current.has_value()) {
      return nullptr;
    }
    const auto it = std::ranges::find(m_list.steps, *m_current, &Step::id);
    return it == m_list.steps.end() ? nullptr : &*it;
  }

  bool StepsModel::installing() const {
    return m_state == RunnerState::Working && (m_current == StepId::Packages || m_current == StepId::Flatpak);
  }

  bool StepsModel::busy() const {
    switch (m_state) {
    case RunnerState::Marking:
    case RunnerState::Working:
    case RunnerState::Asking:
    case RunnerState::Recording:
      return true;
    case RunnerState::Idle:
    case RunnerState::Offered:
    case RunnerState::Failed:
    case RunnerState::ByHand:
      break;
    }
    return false;
  }

  std::optional<StepId> StepsModel::firstOpen() const {
    const auto it = std::ranges::find_if(m_list.steps, &Step::open);
    return it == m_list.steps.end() ? std::nullopt : std::optional(it->id);
  }

  void StepsModel::adopt(StepList list) {
    m_list = std::move(list);
    m_error.reset();
    m_stale = false;
    if (current() == nullptr) {
      m_current.reset();
    }
  }

  void StepsModel::stop() {
    if (m_chain) {
      m_stopped = true;
    }
  }

  RunnerEffect StepsModel::begin() {
    m_error.reset();
    const Step& step = *current();
    if (step.phase == StepPhase::Running) {
      m_state = RunnerState::Working;
      m_ticket = m_actions.begin();
      return {.kind = RunnerEffect::Kind::Run, .id = step.id};
    }
    m_state = RunnerState::Marking;
    return {.kind = RunnerEffect::Kind::Mark, .id = step.id};
  }

  RunnerEffect StepsModel::advance() {
    m_current = firstOpen();
    const Step* step = current();
    if (step == nullptr) {
      m_state = RunnerState::Idle;
      stop();
      m_chain = false;
      // Another setup may have steps left.
      return {.kind = RunnerEffect::Kind::Read};
    }
    if (step->id == StepId::ByHand) {
      m_state = RunnerState::ByHand;
      stop();
      return {};
    }
    if (step->phase == StepPhase::Failed) {
      m_state = RunnerState::Failed;
      stop();
      return {};
    }
    return begin();
  }

  RunnerEffect StepsModel::settle() {
    m_chain = false;
    m_current = firstOpen();
    const Step* step = current();
    if (step == nullptr) {
      m_state = RunnerState::Idle;
    } else if (step->id == StepId::ByHand) {
      m_state = RunnerState::ByHand;
    } else if (step->phase == StepPhase::Failed) {
      m_state = RunnerState::Failed;
    } else {
      m_state = RunnerState::Offered;
    }
    return {};
  }

  RunnerEffect StepsModel::record(StepPhase to, std::string message) {
    m_actions.cancel();
    m_state = RunnerState::Recording;
    return {.kind = RunnerEffect::Kind::Record, .id = *m_current, .to = to, .message = std::move(message)};
  }

  RunnerEffect StepsModel::skipCurrent() {
    // The helper skips no step it holds as running.
    if (current()->phase == StepPhase::Running) {
      m_skipAfterFail = true;
      return record(StepPhase::Failed, std::string(kStoppedMessage));
    }
    return record(StepPhase::Skipped, {});
  }

  RunnerEffect StepsModel::takeNext() {
    adopt(*std::exchange(m_next, std::nullopt));
    m_skipAll = false;
    if (m_held) {
      return settle();
    }
    m_chain = true;
    return advance();
  }

  RunnerEffect StepsModel::helperFailed(const Error& error) {
    m_actions.cancel();
    // Another setup was kept meanwhile: its steps are what matters now.
    if (m_next.has_value()) {
      return takeNext();
    }
    m_state = current() != nullptr && current()->id == StepId::ByHand ? RunnerState::ByHand : RunnerState::Failed;
    m_error = error;
    m_stale = true;
    stop();
    return {.kind = RunnerEffect::Kind::Resync};
  }

  RunnerEffect StepsModel::resynced(Result<StepList> result) {
    if (!std::exchange(m_stale, false) || !result.has_value() || result->number != m_list.number) {
      return {};
    }
    const std::optional<Error> error = m_error;
    adopt(std::move(*result));
    // The step ended at the helper after all.
    if (current() == nullptr || !current()->open()) {
      return settle();
    }
    m_error = error;
    return {};
  }

  RunnerEffect StepsModel::took(StepList list) {
    if (busy()) {
      m_next = std::move(list);
      return {};
    }
    adopt(std::move(list));
    m_skipAll = false;
    if (!firstOpen().has_value()) {
      settle();
      return {.kind = RunnerEffect::Kind::Read};
    }
    if (m_held) {
      return settle();
    }
    m_chain = true;
    return advance();
  }

  RunnerEffect StepsModel::read(std::optional<StepList> list) {
    if (busy()) {
      return {};
    }
    adopt(std::move(list).value_or(StepList{}));
    return settle();
  }

  RunnerEffect StepsModel::start() {
    switch (m_state) {
    case RunnerState::Offered:
    case RunnerState::Failed:
      if (m_held || m_stale || current() == nullptr) {
        break;
      }
      m_chain = true;
      return begin();
    case RunnerState::Idle:
    case RunnerState::Marking:
    case RunnerState::Working:
    case RunnerState::Asking:
    case RunnerState::Recording:
    case RunnerState::ByHand:
      break;
    }
    return {};
  }

  RunnerEffect StepsModel::skip() {
    if (m_stale) {
      return {};
    }
    switch (m_state) {
    case RunnerState::Failed:
    case RunnerState::Asking:
      return skipCurrent();
    case RunnerState::Offered:
      m_skipAll = true;
      return skipCurrent();
    case RunnerState::ByHand:
      return record(StepPhase::Skipped, {});
    case RunnerState::Idle:
    case RunnerState::Marking:
    case RunnerState::Working:
    case RunnerState::Recording:
      break;
    }
    return {};
  }

  RunnerEffect StepsModel::cancel() {
    // A Flatpak install is our own process; a package transaction cannot be stopped.
    if (m_state != RunnerState::Working || m_current != StepId::Flatpak) {
      return {};
    }
    m_chain = false;
    return record(StepPhase::Failed, std::string(kStoppedMessage));
  }

  RunnerEffect StepsModel::accept() {
    if (m_state != RunnerState::Asking) {
      return {};
    }
    m_state = RunnerState::Working;
    return {.kind = RunnerEffect::Kind::Answer, .id = *m_current};
  }

  RunnerEffect StepsModel::hold() {
    m_held = true;
    m_chain = false;
    m_skipAll = false;
    m_next.reset();
    return m_state == RunnerState::Asking ? record(StepPhase::Failed, std::string(kStoppedMessage)) : RunnerEffect{};
  }

  RunnerEffect StepsModel::marked(Result<StepList> result) {
    if (m_state != RunnerState::Marking) {
      return {};
    }
    if (!result.has_value()) {
      return helperFailed(result.error());
    }
    adopt(std::move(*result));
    if (current() == nullptr || m_held) {
      return settle();
    }
    m_state = RunnerState::Working;
    m_ticket = m_actions.begin();
    return {.kind = RunnerEffect::Kind::Run, .id = *m_current};
  }

  RunnerEffect StepsModel::finished(LatestRequest::Ticket ticket, ActionEnd end) {
    if (!m_actions.current(ticket) || (m_state != RunnerState::Working && m_state != RunnerState::Asking)) {
      return {};
    }
    switch (end.kind) {
    case ActionEnd::Kind::Asks:
      m_state = RunnerState::Asking;
      stop();
      return {};
    case ActionEnd::Kind::Done:
      return record(StepPhase::Done, {});
    case ActionEnd::Kind::Failed:
      break;
    }
    return record(StepPhase::Failed, std::move(end.message));
  }

  void StepsModel::resumed(LatestRequest::Ticket ticket) {
    if (m_actions.current(ticket) && m_state == RunnerState::Asking) {
      m_state = RunnerState::Working;
    }
  }

  RunnerEffect StepsModel::recorded(Result<StepList> result) {
    if (m_state != RunnerState::Recording) {
      return {};
    }
    if (!result.has_value()) {
      m_skipAfterFail = false;
      m_skipAll = false;
      return helperFailed(result.error());
    }
    adopt(std::move(*result));
    if (std::exchange(m_skipAfterFail, false) && current() != nullptr) {
      return record(StepPhase::Skipped, {});
    }
    if (m_next.has_value()) {
      return takeNext();
    }
    if (m_skipAll) {
      const auto next = std::ranges::find_if(m_list.steps, [](const Step& step) {
        return step.open() && step.id != StepId::ByHand;
      });
      if (next != m_list.steps.end()) {
        m_current = next->id;
        return skipCurrent();
      }
      m_skipAll = false;
      return settle();
    }
    if (const Step* step = current(); step != nullptr && step->phase == StepPhase::Failed) {
      m_state = RunnerState::Failed;
      stop();
      return {};
    }
    return m_chain ? advance() : settle();
  }

} // namespace setup
