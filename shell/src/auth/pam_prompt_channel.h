#pragma once

#include "security/secure_buffer.h"

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <utility>

// Hands the user's answer from the main loop to the worker that runs the PAM stack and waits for it, one prompt at a
// time.
class PamPromptChannel {
public:
  // Worker: blocks until answer() or cancel(); nullopt after a cancel or the timeout.
  [[nodiscard]] std::optional<security::SecureBuffer> wait(std::chrono::milliseconds timeout) {
    std::unique_lock lock(m_mutex);
    (void)m_wake.wait_for(lock, timeout, [this] { return m_cancelled || m_answer.has_value(); });
    if (m_cancelled) {
      return std::nullopt;
    }
    return std::exchange(m_answer, std::nullopt);
  }

  void answer(security::SecureBuffer answer) {
    {
      const std::scoped_lock lock(m_mutex);
      m_answer = std::move(answer);
    }
    m_wake.notify_one();
  }

  // Ends the check: this and every later prompt of it get no answer.
  void cancel() {
    {
      const std::scoped_lock lock(m_mutex);
      m_cancelled = true;
      m_answer.reset();
    }
    m_wake.notify_one();
  }

private:
  std::mutex m_mutex;
  std::condition_variable m_wake;
  std::optional<security::SecureBuffer> m_answer;
  bool m_cancelled = false;
};
