#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

enum class UpdateRunState : std::uint8_t { Idle, Running, Done, NeedsChoice, Failed };
// Install is the full update with packages added to the same transaction, so it does what the other two do.
enum class UpdateScope : std::uint8_t { All, Andromeda, Install };

struct UpdateRequest {
  UpdateScope scope = UpdateScope::All;
  // Not empty: "yes" to these questions.
  std::vector<std::string> accepted;
  // Of an Install.
  std::vector<std::string> packages;
  bool operator==(const UpdateRequest&) const = default;
};

// The system update run as the shell sees it. Every transition returns the request to send to the helper now, if
// any. A request while a run is going waits in one slot (a later one replaces it) and starts when that run ends.
class UpdateRun {
public:
  [[nodiscard]] UpdateRunState state() const noexcept { return m_state; }
  [[nodiscard]] const std::optional<UpdateRequest>& queued() const noexcept { return m_queued; }
  // Empty while a run the shell did not start goes on.
  [[nodiscard]] std::optional<UpdateScope> runningScope() const noexcept { return m_runningScope; }

  [[nodiscard]] std::optional<UpdateRequest> request(UpdateRequest request) {
    if (m_state != UpdateRunState::Running) {
      return start(std::move(request));
    }
    const bool install = request.scope == UpdateScope::Install;
    // The run going now already does this.
    if (!install && request.accepted.empty()
        && (m_runningScope == request.scope || m_runningScope == UpdateScope::Install)) {
      return std::nullopt;
    }
    // A waiting install does the update too, and only it installs the apps.
    if (!install && m_queued.has_value() && m_queued->scope == UpdateScope::Install) {
      return std::nullopt;
    }
    m_queued = std::move(request);
    return std::nullopt;
  }

  // A waiting install is not wanted any more.
  void unqueueInstall() {
    if (installQueued()) {
      m_queued.reset();
    }
  }

  // A run the shell did not start (another session, the CLI, tonight's timer) goes on: its end starts ours.
  void runSeen() {
    if (m_state != UpdateRunState::Running) {
      m_state = UpdateRunState::Running;
      m_runningScope.reset();
    }
  }

  // A queued request starts at once, so Done is never seen between the two runs. A question waits for the user; a
  // waiting install asks its own.
  [[nodiscard]] std::optional<UpdateRequest> finished(bool ok, bool asksQuestions) {
    if (asksQuestions && !installQueued()) {
      m_queued.reset();
      m_state = UpdateRunState::NeedsChoice;
      return std::nullopt;
    }
    if (auto next = std::exchange(m_queued, std::nullopt)) {
      return start(std::move(*next));
    }
    m_state = ok ? UpdateRunState::Done : UpdateRunState::Failed;
    return std::nullopt;
  }

  // The helper refused our call (polkit cancel or error) or exited mid-run: only a waiting install still runs.
  [[nodiscard]] std::optional<UpdateRequest> stopped(bool cancelled) {
    if (installQueued()) {
      return start(std::move(*std::exchange(m_queued, std::nullopt)));
    }
    m_queued.reset();
    m_state = cancelled ? UpdateRunState::Idle : UpdateRunState::Failed;
    return std::nullopt;
  }

  // Check Now leaves a NeedsChoice or Failed result.
  void dismiss() {
    if (m_state == UpdateRunState::NeedsChoice || m_state == UpdateRunState::Failed) {
      m_state = UpdateRunState::Idle;
    }
  }

private:
  [[nodiscard]] bool installQueued() const noexcept {
    return m_queued.has_value() && m_queued->scope == UpdateScope::Install;
  }

  std::optional<UpdateRequest> start(UpdateRequest request) {
    m_state = UpdateRunState::Running;
    m_runningScope = request.scope;
    m_queued.reset();
    return request;
  }

  UpdateRunState m_state = UpdateRunState::Idle;
  std::optional<UpdateScope> m_runningScope;
  std::optional<UpdateRequest> m_queued;
};
