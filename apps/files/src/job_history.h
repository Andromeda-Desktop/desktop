#pragma once

#include "files/file_ops_client.h"

#include <algorithm>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// Undo and Redo: the daemon's undoable jobs, newest last. One history for the app, whichever window started a job and
// whichever shows its end.
class JobHistory {
public:
  enum class Step : std::uint8_t { Undo, Redo };

  [[nodiscard]] std::vector<std::string>& jobs(Step step) noexcept { return step == Step::Undo ? m_undo : m_redo; }

  // A job on its way back to the daemon; `at` is its place in the list.
  struct Taken {
    Step step = Step::Undo;
    std::string job;
    std::size_t at = 0;
  };
  // The newest job. It leaves the list at once, so a second press during the call takes the one before.
  [[nodiscard]] std::optional<Taken> take(Step step) {
    auto& list = jobs(step);
    if (list.empty()) {
      return std::nullopt;
    }
    Taken taken{.step = step, .job = std::move(list.back()), .at = list.size() - 1};
    list.pop_back();
    return taken;
  }
  // The daemon did not take it. `known` is the job as the daemon has it now: one that is gone (the daemon started anew)
  // or has nothing left to undo would only stand in the way of the older ones.
  void refused(const Taken& taken, const FileOpsClient::Job* known) {
    auto& list = jobs(taken.step);
    if (known != nullptr && known->undoable && !std::ranges::contains(list, taken.job)) {
      list.insert(list.begin() + static_cast<std::ptrdiff_t>(std::min(taken.at, list.size())), taken.job);
    }
  }
  // The daemon runs it as `job`; a Retry can come after refused().
  void accepted(const Taken& taken, const std::string& job) {
    std::erase(jobs(taken.step), taken.job);
    m_running[job] = taken.step;
  }
  // A job is done, once each: an undo feeds Redo; a redo or any new job feeds Undo, and a new job ends the redo history.
  // True: Undo takes it back.
  bool ended(const FileOpsClient::Job& job) {
    std::optional<Step> step;
    if (const auto node = m_running.extract(job.path)) {
      step = node.mapped();
    }
    if (job.state != "done" || !job.undoable) {
      return false;
    }
    if (step == Step::Undo) {
      m_redo.push_back(job.path);
      return false;
    }
    m_undo.push_back(job.path);
    if (!step.has_value()) {
      m_redo.clear();
    }
    return true;
  }

private:
  std::vector<std::string> m_undo;
  std::vector<std::string> m_redo;
  std::map<std::string, Step> m_running; // undo jobs of the daemon, and which list they came from
};
