#pragma once

#include "files/file_ops_client.h"

#include <cstdint>
#include <functional>
#include <set>
#include <string>
#include <utility>

// Jobs whose last window closed: they go on in the daemon until the next window takes them. Nobody is there to answer a
// question, and one without an answer would hold its job, and the daemon, for good.
class UnattendedJobs {
public:
  using Cancel = std::function<void(const std::string& job)>;

  // `known`: the job as the daemon has it, null when it is not read yet. One that waits for the person ends here.
  void leave(const std::string& job, const FileOpsClient::Job* known, const Cancel& cancel) {
    if (known != nullptr && (known->state == "conflict" || known->state == "paused")) {
      m_stopped.insert(job);
      cancel(job);
    } else {
      m_jobs.insert(job);
    }
  }

  enum class Change : std::uint8_t { None, Stopped, Ended };
  // Stopped: it came to a question and is cancelled.
  Change changed(const FileOpsClient::Job& job, const Cancel& cancel) {
    if (job.finished()) {
      return m_jobs.erase(job.path) + m_stopped.erase(job.path) > 0 ? Change::Ended : Change::None;
    }
    if (job.state != "conflict" || m_jobs.erase(job.path) == 0) {
      return Change::None;
    }
    m_stopped.insert(job.path);
    cancel(job.path);
    return Change::Stopped;
  }

  // For the window that opened.
  [[nodiscard]] std::set<std::string> take() { return std::exchange(m_jobs, {}); }

private:
  std::set<std::string> m_jobs;
  std::set<std::string> m_stopped; // cancelled here: what they had changed by then can still be undone
};
